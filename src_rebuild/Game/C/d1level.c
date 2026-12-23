// [A] Driver 1 cities inside the Driver 2 engine
//
// Driver 1 levels use the same lump file layout as Driver 2 does, but differ in:
//
//	- world scale: a road tile is 1500 units in Driver 1 and 1024 in Driver 2
//	- map regions: 30x30 cells instead of 32x32, objects are not packed
//	- road surfaces: a height field with surface polygons per tile model instead of BSP planes
//	- car models: traffic has no point normals, player cars have no low detail models
//	- cosmetics: they are stored in the executable instead of LCF files
//
// The level file is converted in memory when the city gets loaded. The road surfaces are not
// converted, they are looked up here directly (see D1_GetCell).

#ifndef PSX
#include <vector>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#endif

#include "driver2.h"
#include "d1level.h"
#include "system.h"
#include "mission.h"
#include "cosmetic.h"
#include "cars.h"
#include "denting.h"
#include "models.h"
#include "map.h"
#include "spool.h"
#include "pedest.h"
#include "dr2roads.h"
#include "texture.h"
#include "glaunch.h"

#ifndef PSX

#include "../utils/fs.h"
#include "ASM/rnc_2.h"

typedef std::vector<char> D1Buffer;

int gWantedD1City = -1;

#define D1_TILE_SIZE		1500
#define D2_TILE_SIZE		1024
#define D1_REGION_SIZE		30

// map.h has those as values of the level which is loaded at the moment
#define D2_REGION_SIZE		32
#define D2_CELL_SIZE		2048

// it has no name in Driver 2 enumeration, pedestrians walk only there
#define D2_SURF_PAVEMENT	12

#define D1_REGION_CELLS		(D1_REGION_SIZE * D1_REGION_SIZE)
#define D1_REGION_TILES		(D1_REGION_SIZE * 2)
#define D1_MAX_SURF_TYPES	900
#define D1_EXE_COS_SIZE		100

#define D1_ROAD_JUNCTION	0x4000		// road map values
#define D1_ROAD_PAVEMENT	0x8000
#define D1_ROAD_NONE		0xffff

#define D2_ID_JUNCTION		0x2000		// Driver 2 road number

struct D1_CITY
{
	const char* levelFile;
	const char* dentingFile;
	int cosmeticIndex;			// first record in the executable
	int startPos[3];			// Take a Ride start: x, z, rotation
	int numPlayerCars;
	int trafficCar;				// player car which drives in the traffic too
};

static const D1_CITY d1Cities[D1_NUM_LEVELS] =
{
	{ "LEVELS\\MIAMI.LEV",		"DTM.BIN", 0,	{ 134000, 420739, 3072 }, 4, 2 },
	{ "LEVELS\\FRISCO.LEV",		"DTF.BIN", 8,	{ -389478, 179363, 0 }, 4, 1 },
	{ "LEVELS\\LA.LEV",			"DTL.BIN", 24,	{ 376863, -217530, 5 }, 4, 0 },
	{ "LEVELS\\NEWYORK.LEV",	"DTN.BIN", 32,	{ -136176, -358832, 0 }, 5, 1 },
};

// colors of the road markings without texture: white, yellow.
// Colors stored in polygons are not used by the game and are too bright in some tiles
static const u_char d1MarkingColors[D1_NUM_LEVELS][2][3] =
{
	{ { 239, 239, 239 }, { 223, 192, 95 } },
	{ { 188, 180, 176 }, { 186, 166, 111 } },
	{ { 72, 69, 69 }, { 67, 50, 0 } },
	{ { 126, 119, 116 }, { 120, 99, 41 } },
};

static const char* d1Folder = "DRIVER1\\";

// polygon structure sizes by type
static const int d1PolySizes[32] = {
	8, 12, 16, 24, 20, 20, 28, 32,
	8, 12, 16, 16, 0, 0, 0, 0,
	12, 12, 12, 16, 20, 20, 24, 24,
	0, 0, 0, 0, 0, 0, 0, 0
};

// Driver 1 spool record has the same layout as in Driver 2
struct D1_SURFPOLY
{
	XYPAIR pt[4];
	int nx, ny, nz, d;
	short numVerts;
	short pad;
};

struct D1_SURFINFO
{
	short type;
	short info;
	short heading;
	short numPolys;
	// polygons follow
};

// everything needed from the Driver 1 file while driving
static struct
{
	int level;					// GameLevel it was converted for
	bool night;					// clothes of pedestrians are different

	D1Buffer source;			// original file (surface lump points here)
	D1Buffer converted;			// Driver 2 format file

	int cellsAcross, cellsDown;
	int regionsAcross, regionsDown;
	int shiftX, shiftZ;			// Driver 1 cell to Driver 2 cell

	int tilesAcross, tilesDown;	// road map
	int unitXMid, unitZMid;

	std::vector<int> tiles;		// road heights (roadh)
	std::vector<u_short> roads;	// what is on the tile (roadm), then Driver 2 road numbers
	std::vector<bool> isTrafficLight;	// for each model
	std::vector<XYPAIR> trafficLights;	// positions in Driver 1 scale
	std::vector<Spool> spool;	// original region records
	std::vector<u_int> modelFlags;	// shape_flags | flags2 << 16

	D1_SURFINFO* surfaces[D1_MAX_SURF_TYPES];
} d1 = { -1 };

//----------------------------------------------------------------------------------
// Helpers

static bool D1_ReadFile(const char* name, D1Buffer& out)
{
	char path[256];
	sprintf(path, "%s%s", d1Folder, name);
	FS_FixPathSlashes(path);

	FILE* fp = fopen(path, "rb");
	if (!fp)
		return false;

	fseek(fp, 0, SEEK_END);
	int size = ftell(fp);
	fseek(fp, 0, SEEK_SET);

	out.resize(size);
	bool ok = size > 0 && fread(out.data(), 1, size, fp) == (size_t)size;
	fclose(fp);

	return ok;
}

// Overhead map of Driver 1 is stored turned by 90 degrees: north is on the right side.
// Makes unpacked 32x32 tiles for the map of specified size
void D1_UnpackOverlayMap(char* lump, char* tiles, int width, int height)
{
	const u_short* offsets = (const u_short*)lump;
	int srcAcross = height / 32;
	int srcTiles = srcAcross * (width / 32);

	std::vector<u_char> source(srcTiles * 512, 0);

	for (int i = 0; i < srcTiles; i++)
	{
		// unpacked data might be a bit longer
		u_char tile[2048] = { 0 };
		UnpackRNC(lump + offsets[i], (char*)tile);
		memcpy(&source[i * 512], tile, 512);
	}

	for (int y = 0; y < height; y++)
	{
		for (int x = 0; x < width; x++)
		{
			int sx = height - 1 - y;
			int sy = x;

			const u_char* src = &source[(sx / 32 + sy / 32 * srcAcross) * 512 + (sy & 31) * 16 + (sx & 31) / 2];
			int color = (sx & 1) ? *src >> 4 : *src & 15;

			u_char* dst = (u_char*)tiles + (x / 32 + y / 32 * (width / 32)) * 512 + (y & 31) * 16 + (x & 31) / 2;
			*dst = (x & 1) ? (*dst & 0x0f) | color << 4 : (*dst & 0xf0) | color;
		}
	}
}

// reads a part of the file from Driver 1 folder
int D1_LoadFileSeg(const char* name, char* addr, int offset, int size)
{
	char path[256];
	sprintf(path, "%s%s", d1Folder, name);
	FS_FixPathSlashes(path);

	FILE* fp = fopen(path, "rb");
	if (!fp)
		return 0;

	fseek(fp, offset, SEEK_SET);
	int numRead = (int)fread(addr, 1, size, fp);
	fclose(fp);

	return numRead;
}

static int D1_Scale(int value)
{
	return (int)floor(value * (double)D2_TILE_SIZE / D1_TILE_SIZE + 0.5);
}

static void PutBytes(D1Buffer& buf, const void* data, int size)
{
	buf.insert(buf.end(), (const char*)data, (const char*)data + size);
}

static void PutInt(D1Buffer& buf, int value)
{
	PutBytes(buf, &value, 4);
}

static void PadTo(D1Buffer& buf, int align)
{
	while (buf.size() % align)
		buf.push_back(0);
}

static void PutLump(D1Buffer& buf, int type, const void* data, int size)
{
	PutInt(buf, type);
	PutInt(buf, size);
	PutBytes(buf, data, size);
	PadTo(buf, 4);
}

static void PutLump(D1Buffer& buf, int type, const D1Buffer& data)
{
	PutLump(buf, type, data.data(), (int)data.size());
}

struct D1_LUMP
{
	char* data;
	int size;
};

// collects the lumps of DATA1 or DATA2
static void D1_FindLumps(char* section, D1_LUMP* lumps)
{
	int count = *(int*)(section + 8);
	char* ptr = section + 12;

	for (int i = 0; i < count; i++)
	{
		int type = *(int*)ptr;
		int size = *(int*)(ptr + 4);

		if (type >= 0 && type < 64)
		{
			lumps[type].data = ptr + 8;
			lumps[type].size = size;
		}

		ptr += 8 + ((size + 3) & ~3);
	}
}

int D1_IsAvailable(int level)
{
	char path[256];

	if (level < D1_FIRST_LEVEL || level >= D1_FIRST_LEVEL + D1_NUM_LEVELS)
		return 0;

	sprintf(path, "%s%s", d1Folder, d1Cities[level - D1_FIRST_LEVEL].levelFile);
	FS_FixPathSlashes(path);

	FILE* fp = fopen(path, "rb");
	if (!fp)
		return 0;

	fclose(fp);
	return 1;
}

int D1_NumPlayerCars(int level)
{
	return d1Cities[level - D1_FIRST_LEVEL].numPlayerCars;
}

//----------------------------------------------------------------------------------
// Map models

// Ground models are bigger than the grid step and overlap their neighbours, Driver 1 relied on drawing order there.
// Overlapping surfaces flicker with depth buffer so models are cut down to the grid.
static void D1_TrimGroundModel(MODEL* model, SVECTOR* verts)
{
	const int step = 750;		// half of the tile
	const int maxOverlap = 60;

	int count = model->num_vertices;
	int minY = 32767, maxY = -32768;
	int size = 0;

	for (int i = 0; i < count; i++)
	{
		minY = MIN(minY, verts[i].vy);
		maxY = MAX(maxY, verts[i].vy);
		size = MAX(size, MAX(abs(verts[i].vx), abs(verts[i].vz)));
	}

	bool isGround = (model->shape_flags & 0x400) || (model->flags2 & 0x8000) || maxY - minY <= 30;

	if (!isGround || size <= step)
		return;

	std::vector<SVECTOR> src(verts, verts + count);

	for (int axis = 0; axis < 2; axis++)
	{
		for (int i = 0; i < count; i++)
		{
			int pos = axis ? src[i].vz : src[i].vx;
			int side = axis ? src[i].vx : src[i].vz;
			int edge = abs(pos) / step * step;

			if (edge == 0 || abs(pos) == edge || abs(pos) - edge > maxOverlap)
				continue;

			edge = pos < 0 ? -edge : edge;

			// keep the slope
			int best = 0;
			int height = src[i].vy;

			for (int j = 0; j < count; j++)
			{
				int pos2 = axis ? src[j].vz : src[j].vx;
				int side2 = axis ? src[j].vx : src[j].vz;

				if (abs(side2 - side) > maxOverlap || abs(pos2 - pos) <= MAX(best, step / 2))
					continue;

				best = abs(pos2 - pos);
				height = src[i].vy + (src[j].vy - src[i].vy) * (edge - pos) / (pos2 - pos);
			}

			verts[i].vy += height - src[i].vy;

			if (axis)
				verts[i].vz = edge;
			else
				verts[i].vx = edge;
		}
	}
}

static void D1_ConvertModel(char* data, int size, int index, int numPages)
{
	MODEL* model = (MODEL*)data;

	if (size < (int)sizeof(MODEL))
		return;

	if (index >= 0 && index < (int)d1.modelFlags.size())
		d1.modelFlags[index] = model->shape_flags | model->flags2 << 16;

	// those bits have a different meaning in Driver 2
	model->flags2 &= ~0x7f;

	// polygons
	u_char* poly = (u_char*)data + model->poly_block;
	u_char* end = (u_char*)data + size;

	for (int i = 0; i < model->num_polys; i++)
	{
		int type = poly[0] & 31;
		int polySize = d1PolySizes[type];

		if (polySize == 0 || poly + polySize > end)
			break;

		if (type == 4 || type == 5)		// flat textured with color
		{
			poly[0] = poly[0] & ~31 | type + 16;
			type += 16;
		}
		else if (type == 10 || type == 11)
			poly[3] = 0;
		else if (type == 16)			// flat triangle has other vertex layout, make it a quad
		{
			poly[4] = poly[1];
			poly[5] = poly[2];
			poly[6] = poly[7] = poly[3];
			poly[1] = poly[2] = poly[3] = 0;
			poly[0] = poly[0] & ~31 | 17;
			type = 17;
		}
		else if (type == 17 && (model->shape_flags & SHAPE_FLAG_TILE))
			memcpy(&poly[8], d1MarkingColors[GameLevel - D1_FIRST_LEVEL][poly[1] & 1], 3);

		if ((type == 10 || type == 11 || type >= 20) && poly[1] >= numPages)
		{
			poly[1] = 0;
			poly[2] = 0;
		}

		poly += polySize;
	}

	// first four models are the sky, it is not in world scale
	if (index >= 0 && index < 4)
		return;

	model->bounding_sphere = D1_Scale(model->bounding_sphere);

	// instances use vertices of the parent
	if (model->instance_number != -1)
		return;

	SVECTOR* verts = (SVECTOR*)(data + model->vertices);

	if (model->vertices > 0 && model->vertices + model->num_vertices * (int)sizeof(SVECTOR) <= size)
	{
		D1_TrimGroundModel(model, verts);

		for (int i = 0; i < model->num_vertices; i++)
		{
			verts[i].vx = D1_Scale(verts[i].vx);
			verts[i].vy = D1_Scale(verts[i].vy);
			verts[i].vz = D1_Scale(verts[i].vz);
		}
	}

	if (model->collision_block > 0 && model->collision_block + 4 <= size)
	{
		int count = *(int*)(data + model->collision_block);
		short* box = (short*)(data + model->collision_block + 4);

		if (count < 0 || model->collision_block + 4 + count * 20 > size)
			return;

		for (int i = 0; i < count; i++, box += 10)
		{
			box[1] = D1_Scale(box[1]);	// position
			box[2] = D1_Scale(box[2]);
			box[3] = D1_Scale(box[3]);

			box[7] = D1_Scale(box[7]);	// size
			box[8] = D1_Scale(box[8]);
			box[9] = D1_Scale(box[9]);
		}
	}
}

static void D1_ConvertModelsLump(D1_LUMP& lump, int numPages)
{
	int count = *(int*)lump.data;
	char* ptr = lump.data + 4;

	d1.modelFlags.clear();
	d1.modelFlags.resize(MAX_MODEL_SLOTS, 0);

	for (int i = 0; i < count; i++)
	{
		int size = *(int*)ptr;

		if (size)
			D1_ConvertModel(ptr + 4, size, i, numPages);

		ptr += 4 + size;
	}
}

// models which are loaded with areas are stored in the spool lump
static void D1_ConvertAreaModels(char* spool, int spoolSize, const u_short* areas, int numAreas, int numPages)
{
	std::vector<int> visited;

	for (int i = 0; i < numAreas; i++, areas += 8)
	{
		int offset = areas[1] * CDSECTOR_SIZE;
		int size = ((const u_char*)areas)[8] * CDSECTOR_SIZE;
		bool done = size == 0;

		for (size_t j = 0; j < visited.size(); j++)
			done |= visited[j] == offset;

		if (done || offset + size > spoolSize)
			continue;

		visited.push_back(offset);

		// the last sector lists model numbers
		u_short* list = (u_short*)(spool + offset + size - CDSECTOR_SIZE);
		int count = *list++;

		if (count > CDSECTOR_SIZE / 2 - 1)
			continue;

		char* ptr = spool + offset;
		char* end = spool + offset + size - CDSECTOR_SIZE;

		// check it first, there are unused areas containing garbage
		int valid = 0;
		for (; valid < count && ptr + 4 <= end; valid++)
		{
			int modelSize = *(int*)ptr;
			if (modelSize < (int)sizeof(MODEL) || ptr + 4 + modelSize > end || list[valid] >= MAX_MODEL_SLOTS)
				break;
			ptr += 4 + modelSize;
		}

		if (valid != count)
			continue;

		ptr = spool + offset;
		for (int j = 0; j < count; j++)
		{
			D1_ConvertModel(ptr + 4, *(int*)ptr, list[j], numPages);
			ptr += 4 + *(int*)ptr;
		}
	}
}

//----------------------------------------------------------------------------------
// Pedestrians
//
// Driver 1 has other kind of them and nobody could leave the car there. Models of Tanner, heads, textures,
// clothes and animations come from Rio because it is the only city which has it all on one texture page.

static const char* d1PedModels[] = {
	"TORSO", "HEAD", "U_ARM_RIGHT", "L_ARM_RIGHT", "HAND_RIGHT", "THIGH_RIGHT", "CALF_RIGHT", "FOOT_LEFT",
	"U_ARM_LEFT", "L_ARM_LEFT", "HAND_LEFT", "THIGH_LEFT", "CALF_LEFT", "FOOT_RIGHT", "NECK", "HIPS", "PEDHEAD1"
};

// Driver 1 cities have some of these but colours of clothes don't match
static const char* d1PedTextures[] = {
	"JEANS1", "ARM1", "FOREARM1", "CHEST1", "LOWHEAD", "HEAD1"
};

#define D1_NUM_PED_MODELS	(int)(sizeof(d1PedModels) / sizeof(d1PedModels[0]))
#define D1_NUM_PED_TEXTURES	(int)(sizeof(d1PedTextures) / sizeof(d1PedTextures[0]))

struct D1_PED_PALETTE
{
	int palette;
	int texture;
	char clut[32];
};

struct D1_PEDS
{
	bool valid;

	D1Buffer motion;				// lumps
	D1Buffer models[sizeof(d1PedModels) / sizeof(d1PedModels[0])];
	D1Buffer page;					// texture page as it is stored in the file
	int pageSize;					// not rounded to sectors

	std::vector<TEXINF> textures;
	D1Buffer names;					// names of the textures

	std::vector<D1_PED_PALETTE> palettes;
};

// returns the string number or -1
static int D1_FindName(const D1_LUMP& lump, const char* name)
{
	const char* end = lump.data + lump.size;
	int num = 0;

	for (const char* ptr = lump.data; ptr < end; ptr += strlen(ptr) + 1, num++)
	{
		if (!strcmp(ptr, name))
			return num;
	}

	return -1;
}

static void D1_FindLumpsD2(char* section, int size, D1_LUMP* lumps, D1Buffer* motion)
{
	int pos = 8;

	while (pos + 8 <= size)
	{
		int type = *(int*)(section + pos);
		int lumpSize = *(int*)(section + pos + 4);

		if (type == 0xff || lumpSize < 0 || pos + 8 + lumpSize > size)
			break;

		if (type >= 0 && type < 64)
		{
			lumps[type].data = section + pos + 8;
			lumps[type].size = lumpSize;
		}

		if (type == 22)
			PutLump(*motion, type, section + pos + 8, lumpSize);

		pos += 8 + ((lumpSize + 3) & ~3);
	}
}

static bool D1_LoadPeds(D1_PEDS& peds, bool night)
{
	char path[256];
	peds.valid = false;

	sprintf(path, night ? "%sN%s" : "%s%s", gDataFolder, LevelFiles[3]);
	FS_FixPathSlashes(path);

	FILE* fp = fopen(path, "rb");
	if (!fp)
		return false;

	// spooled data is not needed
	int header[10];
	D1Buffer file;

	if (fread(header, 4, 10, fp) == 10 && header[0] == 37 && header[8] > 0 && header[8] < 0x1000000)
	{
		file.resize(header[8]);
		fseek(fp, 0, SEEK_SET);
		if (fread(file.data(), 1, file.size(), fp) != file.size())
			file.clear();
	}

	fclose(fp);

	if (file.empty() || header[2] + header[3] > header[8] || header[4] + header[5] > header[8] || header[6] + header[7] > header[8])
		return false;

	D1_LUMP lumps[64];
	memset(lumps, 0, sizeof(lumps));

	D1_FindLumpsD2(&file[header[2]], header[3], lumps, &peds.motion);
	D1_FindLumpsD2(&file[header[6]], header[7], lumps, &peds.motion);

	if (!lumps[1].data || !lumps[5].data || !lumps[12].data || !lumps[25].data || !lumps[34].data)
		return false;

	// texture page
	const int* info = (const int*)lumps[34].data;
	int numPages = info[0];
	const char* ptr = lumps[34].data + 8 + (numPages + 1) * sizeof(TP);
	int page = -1;

	for (int i = 0; i < numPages; i++)
	{
		int count = *(const int*)ptr;
		const TEXINF* tex = (const TEXINF*)(ptr + 4);

		for (int j = 0; j < count && page == -1; j++)
		{
			if (!strcmp(lumps[5].data + tex[j].nameoffset, "TAN8F"))
			{
				page = i;
				peds.textures.assign(tex, tex + count);
			}
		}

		ptr += 4 + count * sizeof(TEXINF);
	}

	int numPerms = *(const int*)ptr;
	const XYPAIR* perms = (const XYPAIR*)(ptr + 4);
	int offset = header[4];

	for (int i = 0; i < numPerms && i < 16; i++)
	{
		int size = (perms[i].y + CDSECTOR_SIZE - 1) & ~(CDSECTOR_SIZE - 1);

		if (perms[i].x == page && offset + size <= (int)file.size())
		{
			peds.page.assign(&file[offset], &file[offset] + size);
			peds.pageSize = perms[i].y;
		}

		offset += size;
	}

	if (page == -1 || peds.page.empty())
		return false;

	for (size_t i = 0; i < peds.textures.size(); i++)
	{
		const char* name = lumps[5].data + peds.textures[i].nameoffset;

		peds.textures[i].nameoffset = (u_short)peds.names.size();
		PutBytes(peds.names, name, (int)strlen(name) + 1);
	}

	// models
	std::vector<char*> models;
	int count = *(int*)lumps[1].data;
	char* model = lumps[1].data + 4;

	for (int i = 0; i < count && model + 4 <= lumps[1].data + lumps[1].size; i++)
	{
		models.push_back(model);
		model += 4 + *(int*)model;
	}

	for (int i = 0; i < D1_NUM_PED_MODELS; i++)
	{
		int num = D1_FindName(lumps[12], d1PedModels[i]);

		if (num < 0 || num >= (int)models.size() || *(int*)models[num] < (int)sizeof(MODEL))
			return false;

		int size = *(int*)models[num];
		peds.models[i].assign(models[num] + 4, models[num] + 4 + size);

		// all of them must be on that page
		const MODEL* m = (const MODEL*)peds.models[i].data();
		const u_char* poly = (const u_char*)m + m->poly_block;

		for (int j = 0; j < m->num_polys; j++)
		{
			int type = poly[0] & 31;

			if ((type != 20 && type != 21) || poly[1] != page)
				return false;

			poly += d1PolySizes[type];
		}
	}

	// clothes
	const int* pal = (const int*)lumps[25].data + 1;
	std::vector<const char*> cluts;

	while ((const char*)(pal + 4) <= lumps[25].data + lumps[25].size && *pal != -1)
	{
		D1_PED_PALETTE out;
		int stored = pal[3];

		out.palette = pal[0];
		out.texture = pal[1];
		int palPage = pal[2];

		pal += 4;

		if (stored == -1)
		{
			stored = (int)cluts.size();
			cluts.push_back((const char*)pal);
			pal += 8;
		}

		if (palPage == page && stored < (int)cluts.size())
		{
			memcpy(out.clut, cluts[stored], 32);
			peds.palettes.push_back(out);
		}
	}

	peds.valid = true;
	return true;
}

// Adds pedestrian models and their names to the end of the lists
static void D1_AddPedModels(D1Buffer& modelsLump, D1Buffer& namesLump, D1Buffer& detailLump, D1_LUMP* lumps, const D1_PEDS& peds, int page)
{
	int count = *(int*)lumps[1].data;
	int numNew = peds.valid ? D1_NUM_PED_MODELS : 0;
	const char* end = lumps[1].data + 4;
	const char* names = lumps[12].data;

	for (int i = 0; i < count; i++)
	{
		end += 4 + *(int*)end;

		// the head of Driver 1 is smaller
		if (peds.valid && !strcmp(names, "PEDHEAD1"))
			PutBytes(namesLump, "_EDHEAD1", 9);
		else
			PutBytes(namesLump, names, (int)strlen(names) + 1);

		names += strlen(names) + 1;
	}

	PutInt(modelsLump, count + numNew);
	PutBytes(modelsLump, lumps[1].data + 4, (int)(end - lumps[1].data) - 4);

	for (int i = 0; i < numNew; i++)
	{
		D1Buffer data = peds.models[i];
		MODEL* m = (MODEL*)data.data();
		u_char* poly = (u_char*)m + m->poly_block;

		for (int j = 0; j < m->num_polys; j++)
		{
			poly[1] = page;
			poly += d1PolySizes[poly[0] & 31];
		}

		PutInt(modelsLump, (int)data.size());
		PutBytes(modelsLump, data.data(), (int)data.size());
		PutBytes(namesLump, d1PedModels[i], (int)strlen(d1PedModels[i]) + 1);
	}

	namesLump.push_back(0);

	// there are two tables
	for (int i = 0; i < 2; i++)
	{
		PutBytes(detailLump, lumps[21].data + i * count * 2, count * 2);

		for (int j = 0; j < numNew; j++)
		{
			short none = -1;
			PutBytes(detailLump, &none, 2);
		}
	}
}

// Makes the texture page of pedestrians the last one of those which are always loaded
static bool D1_AddPedTextures(D1Buffer& infoLump, D1Buffer& namesLump, D1Buffer& pages, D1_LUMP* lumps, const D1_PEDS& peds)
{
	const char* info = lumps[34].data;
	int numPages = *(const int*)info;
	int tables = 8 + (numPages + 1) * sizeof(TP);
	int newNames = lumps[5].size;

	namesLump.assign(lumps[5].data, lumps[5].data + lumps[5].size);

	if (!peds.valid || newNames + peds.names.size() > 0xffff || numPages >= 127)
	{
		infoLump.assign(info, info + lumps[34].size);
		return false;
	}

	for (char* ptr = namesLump.data(); ptr < namesLump.data() + newNames; ptr += strlen(ptr) + 1)
	{
		for (int i = 0; i < D1_NUM_PED_TEXTURES; i++)
		{
			if (!strcmp(ptr, d1PedTextures[i]))
			{
				ptr[0] = '_';
				break;
			}
		}
	}

	PutBytes(namesLump, peds.names.data(), (int)peds.names.size());

	const char* ptr = info + tables;
	for (int i = 0; i < numPages; i++)
		ptr += 4 + *(const int*)ptr * sizeof(TEXINF);

	int numPerms = *(const int*)ptr;
	const XYPAIR* perms = (const XYPAIR*)(ptr + 4);

	if (numPerms >= 16)
	{
		infoLump.assign(info, info + lumps[34].size);
		return false;
	}

	PutInt(infoLump, numPages + 1);
	PutBytes(infoLump, info + 4, tables - 4);
	PutBytes(infoLump, info + tables - sizeof(TP), sizeof(TP));
	PutBytes(infoLump, info + tables, (int)(ptr - info) - tables);

	PutInt(infoLump, (int)peds.textures.size());
	for (size_t i = 0; i < peds.textures.size(); i++)
	{
		TEXINF tex = peds.textures[i];
		tex.nameoffset += newNames;
		PutBytes(infoLump, &tex, sizeof(tex));
	}

	XYPAIR newPerms[16];
	memcpy(newPerms, perms, sizeof(newPerms));
	newPerms[numPerms].x = numPages;
	newPerms[numPerms].y = peds.pageSize;

	PutInt(infoLump, numPerms + 1);
	PutBytes(infoLump, newPerms, sizeof(newPerms));
	PutBytes(infoLump, (const char*)(perms + 16), (int)(lumps[34].data + lumps[34].size - (const char*)(perms + 16)));

	// pages of the player cars follow
	int offset = 0;
	for (int i = 0; i < numPerms; i++)
		offset += (perms[i].y + CDSECTOR_SIZE - 1) & ~(CDSECTOR_SIZE - 1);

	pages.insert(pages.begin() + offset, peds.page.begin(), peds.page.end());

	return true;
}

// Places to sit. The origin of the chair is in a different place
static void D1_ConvertChairs(D1Buffer& out, const D1_LUMP& lump)
{
	const SEATED_PEDESTRIANS* src = (const SEATED_PEDESTRIANS*)lump.data;
	int count = lump.data ? lump.size / (int)sizeof(SEATED_PEDESTRIANS) : 0;

	for (int i = 0; i < count && src[i].rotation != 9999; i++)
	{
		SEATED_PEDESTRIANS seat = src[i];
		double angle = seat.rotation * (3.14159265358979 / 2048.0);

		seat.x = D1_Scale(seat.x - (int)(90 * sin(angle)));
		seat.z = D1_Scale(seat.z - (int)(90 * cos(angle)));
		seat.index = 0;

		PutBytes(out, &seat, sizeof(seat));
	}

	SEATED_PEDESTRIANS last;
	memset(&last, 0, sizeof(last));
	last.rotation = 9999;
	PutBytes(out, &last, sizeof(last));
}

// Traffic of Driver 1 has two cars and Driver 2 has more. One of the player cars drives there as well
// so its textures have to be always loaded. There is no memory for more of them:
// with the biggest area all 18 slots before the shadow of Tanner are taken
static void D1_AddTrafficPages(D1Buffer& infoLump, D1Buffer& pages, int level)
{
	const char* ptr = infoLump.data();
	int numPages = *(const int*)ptr;

	ptr += 8 + (numPages + 1) * sizeof(TP);
	for (int i = 0; i < numPages; i++)
		ptr += 4 + *(const int*)ptr * sizeof(TEXINF);

	int* numPerms = (int*)ptr;
	XYPAIR* perms = (XYPAIR*)(numPerms + 1);
	const int* numSpecs = (const int*)(perms + 16);
	const XYPAIR* specs = (const XYPAIR*)(numSpecs + 1);

	int car = d1Cities[level - D1_FIRST_LEVEL].trafficCar;

	carTpages[level][3] = carTpages[level][4] = -1;

	if (*numPerms + 2 > 16)
		return;

	int permsEnd = 0;
	for (int i = 0; i < *numPerms; i++)
		permsEnd += (perms[i].y + CDSECTOR_SIZE - 1) & ~(CDSECTOR_SIZE - 1);

	D1Buffer data;
	XYPAIR found[2];
	int offset = permsEnd, numFound = 0;

	for (int i = 0; i < *numSpecs && i < 16; i++)
	{
		int size = (specs[i].y + CDSECTOR_SIZE - 1) & ~(CDSECTOR_SIZE - 1);

		if (numFound < 2 && (specs[i].x == specTpages[level][car * 2] || specs[i].x == specTpages[level][car * 2 + 1]) &&
			offset + size <= (int)pages.size())
		{
			PutBytes(data, &pages[offset], size);
			found[numFound++] = specs[i];
		}

		offset += size;
	}

	if (numFound != 2)
		return;

	for (int i = 0; i < 2; i++)
	{
		perms[*numPerms + i] = found[i];
		carTpages[level][3 + i] = found[i].x;
	}

	*numPerms += 2;
	pages.insert(pages.begin() + permsEnd, data.begin(), data.end());
}

//----------------------------------------------------------------------------------
// Car models

static bool D1_IsCarPage(int level, int page)
{
	if (carTpages[level][1] == page || carTpages[level][2] == page)
		return true;

	for (int i = 0; i < d1Cities[level - D1_FIRST_LEVEL].numPlayerCars * 2; i++)
	{
		if (specTpages[level][i] == page)
			return true;
	}
	return false;
}

// Makes Driver 2 car model. Returns it's position in the buffer
static int D1_ConvertCarModel(D1Buffer& out, const char* data, int level, bool damaged)
{
	const MODEL* src = (const MODEL*)data;
	const SVECTOR* srcVerts = (const SVECTOR*)(data + src->vertices);

	MODEL dst = *src;
	std::vector<SVECTOR> verts(srcVerts, srcVerts + src->num_vertices);
	std::vector<SVECTOR> pointNormals;
	D1Buffer polys;

	for (size_t i = 0; i < verts.size(); i++)
	{
		verts[i].vx = D1_Scale(verts[i].vx);
		verts[i].vy = D1_Scale(verts[i].vy);
		verts[i].vz = D1_Scale(verts[i].vz);
	}

	if (!damaged)
	{
		bool makeNormals = src->num_point_normals == 0;
		std::vector<double> sums(verts.size() * 3, 0.0);
		const u_char* poly = (const u_char*)data + src->poly_block;

		if (!makeNormals)
		{
			const SVECTOR* n = (const SVECTOR*)(data + src->point_normals);
			pointNormals.assign(n, n + src->num_point_normals);
		}

		for (int i = 0; i < src->num_polys; i++)
		{
			u_char tmp[32] = { 0 };
			int type = poly[0] & 31;
			int size = d1PolySizes[type];

			if (size == 0)
				break;

			memcpy(tmp, poly, size);
			poly += size;

			if (type == 4 || type == 5)
				type += 16;
			else if (type == 16 || type == 17)	// untextured with color, make it dark
			{
				if (type == 16)
				{
					tmp[1] = tmp[4];
					tmp[2] = tmp[5];
					tmp[3] = tmp[6];
					type = 0;
				}
				else
					type = 1;
			}

			bool textured = type >= 20;
			bool quad = type & 1;

			// some of low detail models refer to not existing page
			if (textured && tmp[1] >= 128)
			{
				tmp[1] = carTpages[level][1];
				tmp[2] = 0;
			}

			// car bodies must be drawn shaded and colored
			if (makeNormals && (type == 20 || type == 21) && D1_IsCarPage(level, tmp[1]))
			{
				u_char gt[32] = { 0 };

				memcpy(gt, tmp, 8);				// id, texture, vertices
				memcpy(gt + 12, tmp + 8, 12);	// uv, color

				memcpy(tmp, gt, sizeof(tmp));
				type += 2;
			}

			if (type == 22 || type == 23)
			{
				if (makeNormals)
				{
					int a = tmp[4], b = tmp[5], c = tmp[6];

					// point normals have the same index as vertices do
					memcpy(tmp + 8, tmp + 4, 4);

					double e1[3] = { (double)verts[b].vx - verts[a].vx, (double)verts[b].vy - verts[a].vy, (double)verts[b].vz - verts[a].vz };
					double e2[3] = { (double)verts[c].vx - verts[a].vx, (double)verts[c].vy - verts[a].vy, (double)verts[c].vz - verts[a].vz };
					double n[3] = {
						e1[1] * e2[2] - e1[2] * e2[1],
						e1[2] * e2[0] - e1[0] * e2[2],
						e1[0] * e2[1] - e1[1] * e2[0]
					};

					for (int j = 0; j < (quad ? 4 : 3); j++)
					{
						for (int k = 0; k < 3; k++)
							sums[tmp[4 + j] * 3 + k] += n[k];
					}
				}
			}

			tmp[0] = type;
			PutBytes(polys, tmp, d1PolySizes[type]);
		}

		if (makeNormals)
		{
			pointNormals.resize(verts.size());

			for (size_t i = 0; i < verts.size(); i++)
			{
				double* n = &sums[i * 3];
				double len = sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);

				if (len < 1.0)
				{
					n[1] = 1.0;
					len = 1.0;
				}

				pointNormals[i].vx = (short)(n[0] / len * 4095);
				pointNormals[i].vy = (short)(n[1] / len * 4095);
				pointNormals[i].vz = (short)(n[2] / len * 4095);
				pointNormals[i].pad = 0;
			}
		}
	}

	// data order is important: the game copies the model up to normals or polygons
	int vertsSize = (int)(verts.size() * sizeof(SVECTOR));
	int normalsSize = (int)(pointNormals.size() * sizeof(SVECTOR));

	dst.shape_flags = 0;
	dst.instance_number = -1;
	dst.bounding_sphere = D1_Scale(src->bounding_sphere);
	dst.num_point_normals = (u_short)pointNormals.size();
	dst.vertices = sizeof(MODEL);
	dst.normals = dst.vertices + vertsSize;
	dst.point_normals = dst.normals;
	dst.poly_block = dst.point_normals + normalsSize;
	dst.collision_block = 0;

	PadTo(out, 4);
	int offset = (int)out.size();

	PutBytes(out, &dst, sizeof(MODEL));
	PutBytes(out, verts.data(), vertsSize);
	PutBytes(out, pointNormals.data(), normalsSize);
	PutBytes(out, polys.data(), (int)polys.size());

	return offset;
}

// first lump slot used by player cars in Driver 1
#define D1_LUMP_PLAYER_CAR	5

static void D1_ConvertCarModels(D1Buffer& out, D1_LUMP& lump, int level)
{
	const int* srcOffsets = (const int*)(lump.data + 4);
	const char* srcModels = lump.data + 4 + 160;
	int offsets[40];
	D1Buffer models;

	for (int i = 0; i < 40; i++)
		offsets[i] = -1;

	// police car, two traffic cars and player cars go to special car slots
	for (int i = 0; i < D1_LUMP_PLAYER_CAR + d1Cities[level - D1_FIRST_LEVEL].numPlayerCars; i++)
	{
		int slot = i < D1_LUMP_PLAYER_CAR ? i : D1_FIRST_PLAYER_CAR + i - D1_LUMP_PLAYER_CAR;
		int clean = srcOffsets[i * 3];
		int dam = srcOffsets[i * 3 + 1];
		int low = srcOffsets[i * 3 + 2];

		if (clean < 0)
			continue;

		offsets[slot * 3] = D1_ConvertCarModel(models, srcModels + clean, level, false);
		offsets[slot * 3 + 1] = D1_ConvertCarModel(models, srcModels + (dam < 0 ? clean : dam), level, true);

		if (low < 0 || i >= D1_LUMP_PLAYER_CAR)
			low = clean;

		offsets[slot * 3 + 2] = D1_ConvertCarModel(models, srcModels + low, level, false);
	}

	// Driver 2 has two more traffic cars. The first of them is one of the player cars if it has textures
	int slot = carTpages[level][3] == -1 ? 1 : D1_FIRST_PLAYER_CAR + d1Cities[level - D1_FIRST_LEVEL].trafficCar;

	for (int i = 0; i < 3; i++)
	{
		offsets[3 * 3 + i] = offsets[slot * 3 + i];
		offsets[4 * 3 + i] = offsets[2 * 3 + i];
	}

	offsets[39] = (int)models.size();

	PutInt(out, 13);
	PutBytes(out, offsets, sizeof(offsets));
	PutBytes(out, models.data(), (int)models.size());
	PadTo(out, 4);
}

static void D1_ConvertPalettes(D1Buffer& out, D1_LUMP& lump, const D1_PEDS& peds, int pedPage)
{
	int count = *(int*)lump.data;
	const char* ptr = lump.data + 4;
	std::vector<const char*> unique;

	PutInt(out, count);

	for (int i = 0; i < count; i++, ptr += 12 + 32)
	{
		const int* info = (const int*)ptr;

		if (info[0] < 0 || info[0] > 4 || info[1] < 0 || info[1] > 31)
			continue;

		int clut = -1;
		for (size_t j = 0; j < unique.size() && clut == -1; j++)
		{
			if (!memcmp(unique[j], ptr + 12, 32))
				clut = (int)j;
		}

		if (clut == -1 && unique.size() >= 320)
			continue;

		PutBytes(out, info, 12);
		PutInt(out, clut);

		if (clut == -1)
		{
			PutBytes(out, ptr + 12, 32);
			unique.push_back(ptr + 12);
		}
	}

	for (size_t i = 0; pedPage != -1 && i < peds.palettes.size() && unique.size() + i < 320; i++)
	{
		int info[4] = { peds.palettes[i].palette, peds.palettes[i].texture, pedPage, -1 };
		PutBytes(out, info, sizeof(info));
		PutBytes(out, peds.palettes[i].clut, 32);
	}

	PutInt(out, -1);
}

static void D1_ConvertOverlayMap(D1Buffer& out, D1_LUMP& lump)
{
	const int d1Offsets = 164, d1Data = d1Offsets * 2 + 32;
	const int d2Offsets = 256, d2Data = d2Offsets * 2 + 32;
	const u_short* offsets = (const u_short*)lump.data;

	for (int i = 0; i < d2Offsets; i++)
	{
		u_short offset = (i < d1Offsets ? offsets[i] : offsets[0]) + d2Data - d1Data;
		PutBytes(out, &offset, 2);
	}

	PutBytes(out, lump.data + d1Offsets * 2, lump.size - d1Offsets * 2);
}

//----------------------------------------------------------------------------------
// Map

struct D1_OBJECT
{
	PACKED_CELL_OBJECT packed;
	int region;					// Driver 2 region which uses it. -1 = not used, -2 = many
	int index;					// index inside of region or straddler list
};

static void D1_PackObject(D1_OBJECT& obj, const char* data)
{
	const CELL_OBJECT* co = (const CELL_OBJECT*)data;

	obj.region = -1;
	obj.index = -1;

	if (co->type >= 1024 || abs(co->pos.vx) > 2000000 || abs(co->pos.vz) > 2000000)
	{
		obj.region = -3;	// deleted
		return;
	}

	obj.packed.pos.vx = (u_short)D1_Scale(co->pos.vx);
	obj.packed.pos.vy = (u_short)(D1_Scale(co->pos.vy) << 1);
	obj.packed.pos.vz = (u_short)D1_Scale(co->pos.vz);

	obj.packed.value = co->type << 6 | co->yang & 63;

	if (co->type < d1.isTrafficLight.size() && d1.isTrafficLight[co->type])
	{
		XYPAIR pos = { co->pos.vx, co->pos.vz };
		d1.trafficLights.push_back(pos);
	}
}

static void D1_UnpackCellPointers(const char* data, u_short* out)
{
	int mode = *(const int*)(data + 4);
	const u_short* src = (const u_short*)(data + 8);

	if (mode == 1)
	{
		memcpy(out, src, D1_REGION_CELLS * 2);
		return;
	}

	if (mode != 2)
	{
		memset(out, 0xff, D1_REGION_CELLS * 2);
		return;
	}

	int bit = 0x8000;
	int code = *src++;

	for (int i = 0; i < D1_REGION_CELLS; i++)
	{
		out[i] = (code & bit) ? *src++ : 0xffff;
		bit >>= 1;

		if (bit == 0)
		{
			bit = 0x8000;
			code = *src++;
		}
	}
}

static bool D1_ConvertMap(D1Buffer& mapLump, D1Buffer& spoolInfoLump, D1Buffer& spool, D1_LUMP* lumps)
{
	const OUT_CELL_FILE_HEADER* header = (const OUT_CELL_FILE_HEADER*)lumps[2].data;
	OUT_CELL_FILE_HEADER newHeader = *header;

	int numStraddlers = *(int*)(lumps[2].data + sizeof(OUT_CELL_FILE_HEADER));
	const char* straddlers = lumps[2].data + sizeof(OUT_CELL_FILE_HEADER) + 4;

	d1.cellsAcross = header->cells_across;
	d1.cellsDown = header->cells_down;
	d1.regionsAcross = d1.cellsAcross / D1_REGION_SIZE;
	d1.regionsDown = d1.cellsDown / D1_REGION_SIZE;

	// new map has even number of regions around the center of the world
	int halfAcross = (d1.cellsAcross / 2 + D2_REGION_SIZE - 1) / D2_REGION_SIZE * D2_REGION_SIZE;
	int halfDown = (d1.cellsDown / 2 + D2_REGION_SIZE - 1) / D2_REGION_SIZE * D2_REGION_SIZE;

	int newAcross = halfAcross * 2;
	int newDown = halfDown * 2;
	int newRegionsAcross = newAcross / D2_REGION_SIZE;
	int newRegions = newRegionsAcross * (newDown / D2_REGION_SIZE);

	d1.shiftX = halfAcross - d1.cellsAcross / 2;
	d1.shiftZ = halfDown - d1.cellsDown / 2;

	// parse spool info
	const char* ptr = lumps[26].data;
	int modelSpoolSize = *(int*)ptr;
	int musicSize = *(int*)(ptr + 4);
	ptr += 8 + musicSize;

	int numAreas = *(int*)ptr;
	const char* areas = ptr + 4;
	ptr = areas + numAreas * 32;

	const int* slotsAdd = (const int*)ptr;
	const int* objsAdd = slotsAdd + 4;
	ptr += 12 * 4;

	int numRegions = *(int*)ptr;
	const u_short* regionOffsets = (const u_short*)(ptr + 4);
	const char* regionInfo = ptr + 4 + numRegions * 2 + 4;

	int slotsBase[4] = { 0 }, objsBase[4] = { 0 };
	for (int i = 1; i < 4; i++)
	{
		slotsBase[i] = slotsBase[i - 1] + slotsAdd[i - 1];
		objsBase[i] = objsBase[i - 1] + objsAdd[i - 1];
	}

	Spool emptySpool;
	memset(&emptySpool, 0, sizeof(emptySpool));
	emptySpool.super_region = 0xFF;

	d1.spool.assign(d1.regionsAcross * d1.regionsDown, emptySpool);
	d1.tiles.assign(d1.regionsAcross * d1.regionsDown * D1_REGION_TILES * D1_REGION_TILES, 0);
	d1.roads.assign(d1.tiles.size(), D1_ROAD_NONE);
	d1.trafficLights.clear();

	int tilesPitch = d1.regionsAcross * D1_REGION_TILES;

	std::vector<D1_OBJECT> objects(numStraddlers);
	std::vector<std::vector<int> > cellLists(newAcross * newDown);

	for (int i = 0; i < numStraddlers; i++)
		D1_PackObject(objects[i], straddlers + i * 16);

	for (int r = 0; r < numRegions && r < (int)d1.spool.size(); r++)
	{
		if (regionOffsets[r] == 0xffff)
			continue;

		const Spool rec = *(const Spool*)(regionInfo + regionOffsets[r]);
		d1.spool[r] = rec;

		int rx = r % d1.regionsAcross;
		int rz = r / d1.regionsAcross;
		int barrel = (rx & 1) + (rz & 1) * 2;

		int roadh = (rec.offset + rec.roadm_size) * CDSECTOR_SIZE;
		int cellPtrs = roadh + rec.roadh_size * CDSECTOR_SIZE;
		int cellData = cellPtrs + rec.cell_data_size[1] * CDSECTOR_SIZE;
		int cellObjs = cellData + rec.cell_data_size[0] * CDSECTOR_SIZE;
		int end = cellObjs + rec.cell_data_size[2] * CDSECTOR_SIZE;

		if (end > (int)spool.size())
			return false;

		// road heights. Rows go from north to south
		if (rec.roadh_size)
		{
			const u_int* rle = (const u_int*)&spool[roadh];
			const u_int* rleEnd = (const u_int*)&spool[cellPtrs];
			int* row = &d1.tiles[(d1.regionsDown - 1 - rz) * D1_REGION_TILES * tilesPitch + rx * D1_REGION_TILES];
			u_int n = 0;

			while (n < D1_REGION_TILES * D1_REGION_TILES && rle + 1 < rleEnd)
			{
				for (u_int c = rle[0]; c > 0 && n < D1_REGION_TILES * D1_REGION_TILES; c--, n++)
					row[n / D1_REGION_TILES * tilesPitch + n % D1_REGION_TILES] = rle[1];
				rle += 2;
			}
		}

		// roads and pavements. It has the same order
		if (rec.roadm_size)
		{
			const u_short* rle = (const u_short*)&spool[rec.offset * CDSECTOR_SIZE];
			const u_short* rleEnd = (const u_short*)&spool[roadh];
			u_short* row = &d1.roads[(d1.regionsDown - 1 - rz) * D1_REGION_TILES * tilesPitch + rx * D1_REGION_TILES];
			int n = 0;

			while (*(const int*)rle != -1 && n < D1_REGION_TILES * D1_REGION_TILES && rle + 1 < rleEnd)
			{
				for (int c = rle[0]; c > 0 && n < D1_REGION_TILES * D1_REGION_TILES; c--, n++)
					row[n / D1_REGION_TILES * tilesPitch + n % D1_REGION_TILES] = rle[1];
				rle += 2;
			}
		}

		// objects
		int firstObject = (int)objects.size();
		int numObjects = rec.cell_data_size[2] * CDSECTOR_SIZE / 16;
		if (numObjects > objsAdd[barrel])
			numObjects = objsAdd[barrel];

		objects.resize(firstObject + numObjects);
		for (int i = 0; i < numObjects; i++)
			D1_PackObject(objects[firstObject + i], &spool[cellObjs + i * 16]);

		// linked lists of cells
		u_short cellPtr[D1_REGION_CELLS];
		D1_UnpackCellPointers(&spool[cellPtrs], cellPtr);

		const u_short* links = (const u_short*)&spool[cellData];
		int numLinks = rec.cell_data_size[0] * CDSECTOR_SIZE / 4;

		for (int i = 0; i < D1_REGION_CELLS; i++)
		{
			if (cellPtr[i] == 0xffff)
				continue;

			int cx = rx * D1_REGION_SIZE + i % D1_REGION_SIZE + d1.shiftX;
			int cz = rz * D1_REGION_SIZE + i / D1_REGION_SIZE + d1.shiftZ;
			std::vector<int>& list = cellLists[cx + cz * newAcross];

			int newRegion = cx / D2_REGION_SIZE + cz / D2_REGION_SIZE * newRegionsAcross;
			int link = cellPtr[i];

			for (int guard = 0; guard < 1024 && link >= 0 && link < numLinks; guard++)
			{
				int num = links[link * 2];
				int next = links[link * 2 + 1];
				int id = num < numStraddlers ? num : firstObject + num - numStraddlers - objsBase[barrel];

				if (id >= 0 && id < (num < numStraddlers ? numStraddlers : (int)objects.size()) && objects[id].region != -3)
				{
					list.push_back(id);

					if (objects[id].region == -1)
						objects[id].region = newRegion;
					else if (objects[id].region != newRegion)
						objects[id].region = -2;
				}

				if (next == 0xffff)
					break;

				link = next - slotsBase[barrel];
			}
		}
	}

	// objects which are seen from more than one region are always kept in memory
	D1Buffer newStraddlers;
	int numNewStraddlers = 0;

	for (size_t i = 0; i < objects.size(); i++)
	{
		if (objects[i].region != -2)
			continue;

		objects[i].index = numNewStraddlers++;
		PutBytes(newStraddlers, &objects[i].packed, sizeof(PACKED_CELL_OBJECT));
	}

	// assign regions
	std::vector<std::vector<u_short> > regionCells(newRegions);
	std::vector<std::vector<u_short> > regionPtrs(newRegions);
	std::vector<std::vector<PACKED_CELL_OBJECT> > regionObjs(newRegions);
	int newSlotsAdd[4] = { 0 }, newObjsAdd[4] = { 0 }, newObjsBase[4] = { 0 };

	for (int pass = 0; pass < 2; pass++)
	{
		for (int r = 0; r < newRegions; r++)
		{
			int rx = r % newRegionsAcross;
			int rz = r / newRegionsAcross;
			int barrel = (rx & 1) + (rz & 1) * 2;

			regionCells[r].clear();
			regionPtrs[r].assign(D2_REGION_SIZE * D2_REGION_SIZE, 0xffff);

			for (int i = 0; i < D2_REGION_SIZE * D2_REGION_SIZE; i++)
			{
				const std::vector<int>& list = cellLists[rx * D2_REGION_SIZE + i % D2_REGION_SIZE +
					(rz * D2_REGION_SIZE + i / D2_REGION_SIZE) * newAcross];

				if (list.empty())
					continue;

				regionPtrs[r][i] = (u_short)regionCells[r].size();

				for (size_t j = 0; j < list.size(); j++)
				{
					D1_OBJECT& obj = objects[list[j]];

					if (obj.index == -1)
					{
						obj.index = (int)regionObjs[r].size();
						regionObjs[r].push_back(obj.packed);
					}

					int num = obj.index;
					if (obj.region != -2)
						num += numNewStraddlers + newObjsBase[barrel];

					regionCells[r].push_back((u_short)(num | (j + 1 == list.size() ? 0x8000 : 0)));
				}
			}

			if (pass == 0)
			{
				// whole sectors are loaded
				int slots = ((int)regionCells[r].size() + 1023) / 1024 * 1024;
				int objs = ((int)regionObjs[r].size() + 255) / 256 * 256;

				newSlotsAdd[barrel] = MAX(newSlotsAdd[barrel], slots);
				newObjsAdd[barrel] = MAX(newObjsAdd[barrel], objs);
			}
		}

		for (int i = 1; i < 4; i++)
			newObjsBase[i] = newObjsBase[i - 1] + newObjsAdd[i - 1];
	}

	int totalObjs = numNewStraddlers + newObjsBase[3] + newObjsAdd[3];
	printInfo("D1: map %dx%d, %d straddlers, %d objects in memory\n", newAcross, newDown, numNewStraddlers, totalObjs);

	if (totalObjs > 16384)
	{
		printError("D1: too many objects!\n");
		return false;
	}

	// store regions after the original spool data
	std::vector<u_short> newOffsets(newRegions + newRegionsAcross + 2, 0xffff);
	std::vector<Spool> newSpool;

	for (int r = 0; r < newRegions; r++)
	{
		if (regionCells[r].empty())
			continue;

		PadTo(spool, CDSECTOR_SIZE);

		Spool rec = emptySpool;
		rec.offset = (u_short)(spool.size() / CDSECTOR_SIZE);
		rec.cell_data_size[1] = 2;
		rec.cell_data_size[0] = (u_char)((regionCells[r].size() + 1023) / 1024);
		rec.cell_data_size[2] = (u_char)((regionObjs[r].size() + 255) / 256);
		rec.roadm_size = 3;

		PutInt(spool, 0);
		PutInt(spool, 1);		// not packed
		PutBytes(spool, regionPtrs[r].data(), D2_REGION_SIZE * D2_REGION_SIZE * 2);
		PadTo(spool, CDSECTOR_SIZE);
		spool.resize((rec.offset + 2) * CDSECTOR_SIZE, 0);

		PutBytes(spool, regionCells[r].data(), (int)regionCells[r].size() * 2);
		PadTo(spool, CDSECTOR_SIZE);

		PutBytes(spool, regionObjs[r].data(), (int)(regionObjs[r].size() * sizeof(PACKED_CELL_OBJECT)));
		PadTo(spool, CDSECTOR_SIZE);

		// visibility (everything is visible) and no road surfaces
		PutInt(spool, 4096);
		spool.resize(spool.size() + 3 * CDSECTOR_SIZE - 4, 0);

		newOffsets[r] = (u_short)(newSpool.size() * sizeof(Spool));
		newSpool.push_back(rec);
	}

	// map lump
	newHeader.cells_across = newAcross;
	newHeader.cells_down = newDown;
	newHeader.cell_size = D2_CELL_SIZE;
	newHeader.num_regions = newRegions;
	newHeader.region_size = D2_REGION_SIZE;

	PutBytes(mapLump, &newHeader, sizeof(newHeader));
	PutInt(mapLump, numNewStraddlers);
	PutBytes(mapLump, newStraddlers.data(), (int)newStraddlers.size());

	// spool info lump
	int pvsSizes[4] = { 8192, 8192, 8192, 8192 };

	PutInt(spoolInfoLump, modelSpoolSize);
	PutInt(spoolInfoLump, musicSize);
	PutBytes(spoolInfoLump, lumps[26].data + 8, musicSize);
	PutInt(spoolInfoLump, numAreas);
	PutBytes(spoolInfoLump, areas, numAreas * 32);
	PutBytes(spoolInfoLump, newSlotsAdd, sizeof(newSlotsAdd));
	PutBytes(spoolInfoLump, newObjsAdd, sizeof(newObjsAdd));
	PutBytes(spoolInfoLump, pvsSizes, sizeof(pvsSizes));

	if (newOffsets.size() & 1)
		newOffsets.push_back(0xffff);

	PutInt(spoolInfoLump, (int)newOffsets.size());
	PutBytes(spoolInfoLump, newOffsets.data(), (int)newOffsets.size() * 2);
	PutInt(spoolInfoLump, (int)(newSpool.size() * sizeof(Spool)));
	PutBytes(spoolInfoLump, newSpool.data(), (int)(newSpool.size() * sizeof(Spool)));

	return true;
}

//----------------------------------------------------------------------------------
// Traffic roads
//
// Road of Driver 1 is a rectangle of the road map up to 3 tiles wide. The tile is one lane there, in Driver 2 it is
// a pair of lanes so whole network maps to straights and junctions. There are no curves.

#define D1_MAX_STRAIGHT		60			// length in tiles, it has to fit u_short

#define ROAD_PARKING_BITS	0xC0

struct D1_ROAD
{
	short id;
	short junctions[2];		// order of these is not reliable
	u_char lanes;
	u_char laneDirs;		// 1 = to the north or to the east
	short length;
	u_char flags;
	u_char pad;
	short tile[2];
};

struct D1_ROAD_BOUNDS
{
	int x0, z0, x1, z1;		// tiles from the center of the map, inclusive. Z goes to the south
	int dir;				// 0 = north-south, 1 = east-west (the rest is not cleared)
};

struct D1_JUNCTION
{
	short id;
	u_char lights;
	u_char size;			// width << 4 | height
	char pad[4];
	struct
	{
		short junction, road;
		u_short flags;		// 1 = give way when coming from there
		short pad;
	} exits[4];
	short tile[2];
};

struct D1_STRAIGHT
{
	DRIVER2_STRAIGHT road;
	int x0, z0, x1, z1;		// see D1_ROAD_BOUNDS
	bool used;
	bool throat;			// connects the junction with two one way roads
};

// Builds Driver 2 road network
struct D1_ROADS
{
	std::vector<D1_STRAIGHT> straights;
	std::vector<DRIVER2_JUNCTION> junctions;

	static int NumLanes(const DRIVER2_STRAIGHT& r) { return (r.NumLanes & 15) * 2; }
	static bool IsOpen(const DRIVER2_STRAIGHT& r, int lane) { return r.AILanes >> (lane / 2) & 1; }
	static int LaneDir(const DRIVER2_STRAIGHT& r, int lane) { return r.LaneDirs >> (lane / 2) & 1; }

	static bool IsParking(const DRIVER2_STRAIGHT& r, int lane)
	{
		return (r.NumLanes & 0x40) && lane == 0 || (r.NumLanes & 0x80) && lane == NumLanes(r) - 1;
	}

	void SetBounds(D1_STRAIGHT& s, int x0, int z0, int x1, int z1)
	{
		s.x0 = x0; s.z0 = z0; s.x1 = x1; s.z1 = z1;

		s.road.Midx = (x0 + x1) * (D2_TILE_SIZE / 2);
		s.road.Midz = -(z0 + z1) * (D2_TILE_SIZE / 2);
		s.road.length = (s.road.angle ? x1 - x0 + 1 : z1 - z0 + 1) * D2_TILE_SIZE;
	}

	int AddStraight(int x0, int z0, int x1, int z1, bool eastWest, int lanes, int laneDirs)
	{
		D1_STRAIGHT s;
		memset(&s, 0, sizeof(s));

		s.used = true;
		s.road.angle = eastWest ? 1024 : 0;
		s.road.bing = lanes * D2_TILE_SIZE;
		s.road.NumLanes = lanes;
		s.road.LaneDirs = laneDirs;
		s.road.AILanes = 0xff;
		s.road.packing = 199;

		for (int i = 0; i < 4; i++)
			s.road.ConnectIdx[i] = -1;

		SetBounds(s, x0, z0, x1, z1);
		straights.push_back(s);

		return (int)straights.size() - 1;
	}

	// side of the road: 0 = ahead of its angle, 2 = behind
	void Connect(int road, int side, int id)
	{
		straights[road].road.ConnectIdx[side] = id;
		straights[road].road.ConnectIdx[side + 1] = id;
	}

	void Paint(int id)
	{
		const D1_STRAIGHT& s = straights[id];
		int pitch = d1.regionsAcross * D1_REGION_TILES;

		for (int z = s.z0 + d1.tilesDown / 2; z <= s.z1 + d1.tilesDown / 2; z++)
			for (int x = s.x0 + d1.tilesAcross / 2; x <= s.x1 + d1.tilesAcross / 2; x++)
				d1.roads[z * pitch + x] = id;
	}

	static int MapValue(int x, int z)
	{
		int pitch = d1.regionsAcross * D1_REGION_TILES;

		if (x < 0 || z < 0 || x >= pitch || z >= d1.regionsDown * D1_REGION_TILES)
			return D1_ROAD_NONE;

		return d1.roads[z * pitch + x];
	}

	void AddRoads(const D1_ROAD* roads, const D1_ROAD_BOUNDS* bounds, int count, int level)
	{
		for (int i = 0; i < count; i++)
		{
			const D1_ROAD_BOUNDS& b = bounds[i];
			int n = roads[i].lanes;
			bool eastWest = b.dir & 1;

			// only the count of lanes which go to the north or to the east matters, they are always on the right side
			int forward = 0;
			for (int j = 0; j < n; j++)
				forward += roads[i].laneDirs >> j & 1;

			// 11 roads in New York are made one way by a mistake and there's no way out of some streets
			if (level == D1_FIRST_LEVEL + 3 && n == 2 && forward == 0)
				forward = 1;

			int laneDirs = (1 << n) - 1 & ~((1 << forward) - 1);

			int start = eastWest ? b.x0 : b.z0;
			int tiles = (eastWest ? b.x1 : b.z1) - start + 1;
			int pieces = (tiles + D1_MAX_STRAIGHT - 1) / D1_MAX_STRAIGHT;
			int prev = -1;

			for (int j = 0; j < pieces; j++)
			{
				int length = tiles / pieces + (j < tiles % pieces ? 1 : 0);
				int id;

				if (eastWest)
					id = AddStraight(start, b.z0, start + length - 1, b.z1, true, n, laneDirs);
				else
					id = AddStraight(b.x0, start, b.x1, start + length - 1, false, n, laneDirs);

				DRIVER2_STRAIGHT& r = straights[id].road;

				if (n >= 3 || tiles > D1_MAX_STRAIGHT)
					r.NumLanes |= 0x10;		// faster
				else if (n == 2)
					r.NumLanes |= ROAD_PARKING_BITS;

				if (prev != -1)
				{
					// goes from west to east or from north to south
					Connect(eastWest ? prev : id, 0, eastWest ? id : prev);
					Connect(eastWest ? id : prev, 2, eastWest ? prev : id);
				}

				Paint(id);
				start += length;
				prev = id;
			}
		}
	}

	// two one way roads next to each other are at the same side of the junction, Driver 2 needs one there
	void AddThroat(int junction, int side, int first, int second, const std::vector<XYPAIR>& tiles, const std::vector<int>& values)
	{
		int n = (int)tiles.size();
		int laneDirs = 0, aiLanes = 0xff;
		bool eastWest = side & 1;
		int nearEnd = side < 2 ? 2 : 0;
		int farEnd = 2 - nearEnd;
		int roads[2] = { first, second };

		// lane 0 is at the east or at the south
		for (int i = 0; i < n; i++)
		{
			int road = values[n - 1 - i];

			if (road < 0)
				aiLanes &= ~(1 << i);
			else if (straights[road].road.LaneDirs & 1)
				laneDirs |= 1 << i;
		}

		int id = AddStraight(tiles[0].x - d1.tilesAcross / 2, tiles[0].y - d1.tilesDown / 2,
			tiles[n - 1].x - d1.tilesAcross / 2, tiles[n - 1].y - d1.tilesDown / 2, eastWest, n, laneDirs);

		straights[id].road.NumLanes |= 0x10;
		straights[id].road.AILanes = aiLanes;
		straights[id].throat = true;

		Connect(id, nearEnd, D2_ID_JUNCTION | junction);
		junctions[junction].ExitIdx[side] = id;

		if (straights[first].road.length <= D2_TILE_SIZE && straights[second].road.length <= D2_TILE_SIZE)
		{
			// it replaces them, there is another junction
			static const int offsets[4][2] = { { 0, -1 }, { 1, 0 }, { 0, 1 }, { -1, 0 } };
			int value = MapValue(tiles[0].x + offsets[side][0], tiles[0].y + offsets[side][1]);

			straights[first].used = straights[second].used = false;
			straights[first].road.AILanes = straights[second].road.AILanes = 0;

			if (value >= D1_ROAD_JUNCTION && value < D1_ROAD_PAVEMENT && (value & 0x3fff) < (int)junctions.size())
			{
				Connect(id, farEnd, D2_ID_JUNCTION | value & 0x3fff);
				junctions[value & 0x3fff].ExitIdx[side ^ 2] = id;
			}
		}
		else
		{
			for (int i = 0; i < 2; i++)
			{
				D1_STRAIGHT& s = straights[roads[i]];

				// first one is on the left when it's driven to that end
				straights[id].road.ConnectIdx[farEnd + (side < 2 ? i : 1 - i)] = roads[i];
				Connect(roads[i], nearEnd, id);

				// cars would come to the parking lanes
				s.road.NumLanes &= ~ROAD_PARKING_BITS;

				if (s.road.length > D2_TILE_SIZE)
					SetBounds(s, s.x0 + (side == 1), s.z0 + (side == 2), s.x1 - (side == 3), s.z1 - (side == 0));
			}
		}

		Paint(id);
	}

	void AddJunctions(const D1_JUNCTION* src, int count)
	{
		DRIVER2_JUNCTION empty;
		for (int i = 0; i < 4; i++)
			empty.ExitIdx[i] = -1;
		empty.flags = 0;

		junctions.assign(count, empty);

		for (int i = 0; i < count; i++)
		{
			int x = src[i].tile[0], z = src[i].tile[1];
			int w = src[i].size >> 4, h = src[i].size & 15;

			// north, east, south, west. Some of roads are not listed in Driver 1 data so look around
			for (int side = 0; side < 4; side++)
			{
				bool eastWest = side & 1;
				int n = eastWest ? h : w;

				std::vector<XYPAIR> tiles(n);
				std::vector<int> values(n);
				std::vector<int> found;

				for (int j = 0; j < n; j++)
				{
					tiles[j].x = eastWest ? (side == 1 ? x + w : x - 1) : x + j;
					tiles[j].y = eastWest ? z + j : (side == 0 ? z - 1 : z + h);

					int value = MapValue(tiles[j].x, tiles[j].y);
					values[j] = value < (int)straights.size() ? value : -1;

					// some roads go along the junction
					if (values[j] == -1 || (straights[value].road.angle != 0) != eastWest)
						continue;

					if (found.empty() || found.back() != value)
						found.push_back(value);
				}

				if (found.size() == 1)
				{
					junctions[i].ExitIdx[side] = found[0];
					Connect(found[0], side < 2 ? 2 : 0, D2_ID_JUNCTION | i);
				}
				else if (found.size() == 2)
					AddThroat(i, side, found[0], found[1], tiles, values);
			}
		}
	}

	// N-S roads give way or E-W roads do. Red lights are only where they can be seen
	void SetPriorities(const D1_JUNCTION* src)
	{
		for (size_t i = 0; i < junctions.size(); i++)
		{
			DRIVER2_JUNCTION& jn = junctions[i];
			int giveWay[2] = { 0, 0 }, width[2] = { 0, 0 }, numExits = 0;

			for (int j = 0; j < 4; j++)
			{
				if (jn.ExitIdx[j] == -1)
					continue;

				numExits++;
				width[j & 1] += straights[jn.ExitIdx[j]].road.NumLanes & 15;

				// some of junctions have garbage there
				if (src[i].exits[j].road != -1 && src[i].exits[j].flags < 8)
					giveWay[j & 1] += src[i].exits[j].flags & 1;
			}

			if (giveWay[0] != giveWay[1] ? giveWay[0] > giveWay[1] : width[0] <= width[1])
				jn.flags |= 2;

			int cx = (src[i].tile[0] * 2 + (src[i].size >> 4) - 1 - d1.tilesAcross) * (D1_TILE_SIZE / 2);
			int cz = -(src[i].tile[1] * 2 + (src[i].size & 15) - 1 - d1.tilesDown) * (D1_TILE_SIZE / 2);

			for (size_t j = 0; j < d1.trafficLights.size() && numExits > 2; j++)
			{
				double dx = d1.trafficLights[j].x - cx;
				double dz = d1.trafficLights[j].y - cz;

				// size of the junction is included
				if (fabs(dx) < 1500 + (src[i].size >> 4) * 750 && fabs(dz) < 1500 + (src[i].size & 15) * 750)
				{
					jn.flags |= 1;
					break;
				}
			}
		}
	}

	// the same as GetLeftBoundLane and GetRightBoundLane
	static int BoundLane(const DRIVER2_STRAIGHT& r, int oppDir, bool left)
	{
		int count = NumLanes(r);
		int found = left ? count : (r.NumLanes & 0x40 ? 1 : 0);

		for (int i = 0; i < count; i++)
		{
			int lane = left ? count - 1 - i : i;

			if (!IsOpen(r, lane) || IsParking(r, lane))
				continue;

			found = lane;

			if ((LaneDir(r, lane) != 0) == (oppDir != 0))
				break;
		}

		return found;
	}

	enum { EXIT_FOUND, EXIT_WRONG, EXIT_NONE };

	// checks if cars can leave the road from the lane. It repeats what GetNextRoadInfo does
	int CheckExit(int id, int lane, int* junctionOut)
	{
		const DRIVER2_STRAIGHT& s = straights[id].road;
		int laneDir = LaneDir(s, lane);
		int dir = s.angle + laneDir * 2048 & 4095;
		int next = s.ConnectIdx[laneDir ? 2 : 0];

		*junctionOut = -1;

		if (next == -1)
			return EXIT_WRONG;

		if (!(next & D2_ID_JUNCTION))
		{
			// find the lane by the position
			int along = laneDir ? -s.length / 2 : s.length / 2;
			int lateral = (s.NumLanes & 15) * 512 - (lane * 512 + 256);
			int x = s.Midx + (s.angle ? along : lateral);
			int z = s.Midz + (s.angle ? -lateral : along);

			for (int i = 0; i < 2; i++)
			{
				next = s.ConnectIdx[(laneDir ? 2 : 0) + i];
				if (next == -1 || (next & D2_ID_JUNCTION))
					continue;

				const DRIVER2_STRAIGHT& r = straights[next].road;
				int offset = r.angle ? -(z - r.Midz) : x - r.Midx;
				int newLane = (r.NumLanes & 15) - (offset + 512 >> 9);

				if (newLane >= 0 && newLane < NumLanes(r))
					return IsOpen(r, newLane) && LaneDir(r, newLane) == laneDir ? EXIT_FOUND : EXIT_WRONG;
			}

			return EXIT_WRONG;
		}

		const DRIVER2_JUNCTION& jn = junctions[next & 0x1fff];
		*junctionOut = next & 0x1fff;

		int from = 0;
		while (from < 4 && jn.ExitIdx[from] != id)
			from++;

		if (from == 4)
			return EXIT_WRONG;

		int leftBound = BoundLane(s, laneDir, true);
		int rightBound = BoundLane(s, laneDir, false);

		if (laneDir)
		{
			int tmp = leftBound;
			leftBound = rightBound;
			rightBound = tmp;
		}

		int lanes[3] = { -1, -1, -1 };	// left, straight, right
		int numExits = 0;

		for (int i = 0; i < 3; i++)
		{
			int exit = jn.ExitIdx[from + i + 1 & 3];
			if (exit == -1)
				continue;

			const DRIVER2_STRAIGHT& r = straights[exit].road;
			int newDir = dir + (i - 1) * 1024 & 4095;
			int oppDir = (r.angle - newDir + 1024 & 2048) ? 1 : 0;
			int newLane;

			if (i == 1)
				newLane = oppDir == laneDir ? lane : NumLanes(r) - lane - 1;
			else
				newLane = BoundLane(r, oppDir, i == 2);

			if (newLane < 0 || newLane >= NumLanes(r) || !IsOpen(r, newLane) || IsParking(r, newLane))
				continue;

			if (LaneDir(r, newLane) != oppDir)
				continue;

			lanes[i] = newLane;
			numExits++;
		}

		// turns are made from the outer lanes only
		if (leftBound != rightBound && numExits != 1)
		{
			if (lane == leftBound)
				lanes[2] = -1;
			else if (lane == rightBound)
				lanes[0] = -1;
			else if (lanes[1] != -1)
				lanes[0] = lanes[2] = -1;
		}

		for (int i = 0; i < 3; i++)
		{
			if (lanes[i] != -1)
				return EXIT_FOUND;
		}

		return EXIT_NONE;
	}

	// Cars stop forever on the lanes which don't have the exit. Closes them
	void CloseDeadLanes()
	{
		int numOpened = 0, numClosed = 0;
		bool changed = true;

		while (changed)
		{
			changed = false;

			for (int i = 0; i < (int)straights.size(); i++)
			{
				if (!straights[i].used)
					continue;

				DRIVER2_STRAIGHT& r = straights[i].road;

				for (int j = 0; j < (r.NumLanes & 15); j++)
				{
					int numLanes = 0, numExits = 0;
					bool opened = false;

					for (int lane = j * 2; lane < j * 2 + 2; lane++)
					{
						int junction;

						if (!IsOpen(r, lane) || IsParking(r, lane))
							continue;

						numLanes++;
						int result = CheckExit(i, lane, &junction);

						if (result == EXIT_FOUND)
							numExits++;
						else if (result == EXIT_NONE)
						{
							// parked cars might be in the way
							DRIVER2_JUNCTION& jn = junctions[junction];
							for (int k = 0; k < 4; k++)
							{
								int ahead = jn.ExitIdx[k ^ 2];

								if (jn.ExitIdx[k] == i && ahead != -1 && (straights[ahead].road.NumLanes & ROAD_PARKING_BITS))
								{
									straights[ahead].road.NumLanes &= ~ROAD_PARKING_BITS;
									opened = changed = true;
									numOpened++;
									break;
								}
							}
						}
					}

					if (numLanes && !numExits && !opened)
					{
						r.AILanes &= ~(1 << j);
						changed = true;
						numClosed++;
					}
				}
			}
		}

		int numLit = 0, numUsed = 0;
		for (size_t i = 0; i < junctions.size(); i++)
			numLit += junctions[i].flags & 1;
		for (size_t i = 0; i < straights.size(); i++)
			numUsed += straights[i].used;

		printInfo("D1: %d straights, %d junctions (%d with lights), %d parkings removed, %d lanes closed\n",
			numUsed, (int)junctions.size(), numLit, numOpened, numClosed);
	}
};

static bool D1_ConvertRoads(D1Buffer& straightsLump, D1Buffer& junctionsLump, D1_LUMP* lumps, int level)
{
	int numRoads = *(int*)lumps[8].data;
	int numJunctions = *(int*)lumps[9].data;

	if (sizeof(D1_ROAD) != 16 || sizeof(D1_JUNCTION) != 44 || sizeof(DRIVER2_STRAIGHT) != 28 || sizeof(DRIVER2_JUNCTION) != 12 ||
		lumps[8].size < 4 + numRoads * 16 || lumps[16].size < 4 + numRoads * 20 || lumps[9].size < 4 + numJunctions * 44)
	{
		printError("D1: unexpected road data!\n");
		return false;
	}

	D1_ROADS roads;
	const D1_JUNCTION* junctions = (const D1_JUNCTION*)(lumps[9].data + 4);

	roads.AddRoads((const D1_ROAD*)(lumps[8].data + 4), (const D1_ROAD_BOUNDS*)(lumps[16].data + 4), numRoads, level);
	roads.AddJunctions(junctions, numJunctions);
	roads.SetPriorities(junctions);
	roads.CloseDeadLanes();

	PutInt(straightsLump, (int)roads.straights.size());
	for (size_t i = 0; i < roads.straights.size(); i++)
		PutBytes(straightsLump, &roads.straights[i].road, sizeof(DRIVER2_STRAIGHT));

	PutInt(junctionsLump, numJunctions);
	PutBytes(junctionsLump, roads.junctions.data(), numJunctions * sizeof(DRIVER2_JUNCTION));

	return true;
}

static void D1_InitSurfaces(D1_LUMP& lump)
{
	memset(d1.surfaces, 0, sizeof(d1.surfaces));

	int count = *(int*)lump.data;
	char* ptr = lump.data + 4;

	for (int i = 0; i < count; i++)
	{
		D1_SURFINFO* info = (D1_SURFINFO*)ptr;

		if (info->type >= 0 && info->type < D1_MAX_SURF_TYPES)
			d1.surfaces[info->type] = info;

		ptr += sizeof(D1_SURFINFO) + info->numPolys * sizeof(D1_SURFPOLY);
	}
}

//----------------------------------------------------------------------------------
// Level file

static int D1_AddSection(D1Buffer& file, int index, const char* data, int size)
{
	PadTo(file, CDSECTOR_SIZE);
	int offset = (int)file.size();

	PutBytes(file, data, size);
	PadTo(file, CDSECTOR_SIZE);

	int* lump = (int*)&file[8 + index * 8];
	lump[0] = offset;
	lump[1] = (int)file.size() - offset;

	return offset;
}

int D1_LoadLevel(int level, XYPAIR* cityLumps)
{
	bool night = gTimeOfDay == TIME_NIGHT;

	if (d1.level != level || d1.night != night)
	{
		d1.level = -1;

		if (!D1_ReadFile(d1Cities[level - D1_FIRST_LEVEL].levelFile, d1.source))
			return 0;

		char* src = d1.source.data();
		const int* sections = (const int*)src + 2;	// DATA1, TPAGE, DATA2, SPOOL

		if (*(int*)src != 37 || sections[6] + sections[7] > (int)d1.source.size())
			return 0;

		D1_LUMP lumps[64];
		memset(lumps, 0, sizeof(lumps));

		D1_FindLumps(src + sections[0], lumps);
		D1_FindLumps(src + sections[4], lumps);

		static const int needed[] = { 1, 2, 5, 7, 8, 9, 10, 12, 16, 21, 24, 25, 26, 28, 34 };
		for (int i = 0; i < (int)(sizeof(needed) / sizeof(needed[0])); i++)
		{
			if (!lumps[needed[i]].data)
			{
				printError("D1: lump %d is missing!\n", needed[i]);
				return 0;
			}
		}

		D1Buffer spool(src + sections[6], src + sections[6] + sections[7]);
		D1Buffer mapLump, spoolInfoLump, paletteLump, carLump, overlayLump;

		int numPages = *(int*)lumps[34].data;

		// road map size
		d1.tilesAcross = *(int*)lumps[7].data;
		d1.tilesDown = *(int*)(lumps[7].data + 4);
		d1.unitXMid = (d1.tilesAcross + 1) * (D1_TILE_SIZE / 2);
		d1.unitZMid = d1.tilesDown * (D1_TILE_SIZE / 2);

		D1_InitSurfaces(lumps[10]);

		D1_ConvertModelsLump(lumps[1], numPages);

		const char* areas = lumps[26].data + 8 + *(int*)(lumps[26].data + 4);
		D1_ConvertAreaModels(spool.data(), (int)spool.size(), (const u_short*)(areas + 4), *(int*)areas, numPages);

		// red lights work only where they can be seen
		d1.isTrafficLight.clear();
		for (const char* name = lumps[12].data; name < lumps[12].data + lumps[12].size; name += strlen(name) + 1)
			d1.isTrafficLight.push_back(!strncmp(name, "TLIGHT", 6));

		if (!D1_ConvertMap(mapLump, spoolInfoLump, spool, lumps))
			return 0;

		D1Buffer straightsLump, junctionsLump;
		if (!D1_ConvertRoads(straightsLump, junctionsLump, lumps, level))
			return 0;

		D1_PEDS peds;
		if (!D1_LoadPeds(peds, night))
			printWarning("D1: no Driver 2 pedestrians found, nobody will walk there\n");

		D1Buffer texInfoLump, texNamesLump, modelsLump, modelNamesLump, detailLump, chairsLump;
		D1Buffer pages(src + sections[2], src + sections[2] + sections[3]);

		peds.valid = D1_AddPedTextures(texInfoLump, texNamesLump, pages, lumps, peds);
		D1_AddTrafficPages(texInfoLump, pages, level);
		D1_AddPedModels(modelsLump, modelNamesLump, detailLump, lumps, peds, numPages);
		D1_ConvertChairs(chairsLump, lumps[33]);

		D1_ConvertPalettes(paletteLump, lumps[25], peds, peds.valid ? numPages : -1);
		D1_ConvertCarModels(carLump, lumps[28], level);
		D1_ConvertOverlayMap(overlayLump, lumps[24]);

		// load-time data
		D1Buffer data1(8, 0);
		PutLump(data1, 5, texNamesLump);
		PutLump(data1, 34, texInfoLump);
		PutLump(data1, 12, modelNamesLump);
		PutLump(data1, 25, paletteLump);
		PutLump(data1, 2, mapLump);
		if (peds.valid)
			PutBytes(data1, peds.motion.data(), (int)peds.motion.size());
		PutLump(data1, 28, carLump);
		PutInt(data1, 0xff);
		PutInt(data1, 0);

		// in-memory data
		D1Buffer data2(8, 0);
		int noCurves = 0;

		PutLump(data2, 1, modelsLump);
		PutLump(data2, 26, spoolInfoLump);
		PutLump(data2, 40, straightsLump);
		PutLump(data2, 41, &noCurves, sizeof(noCurves));
		PutLump(data2, 43, junctionsLump);
		PutLump(data2, 24, overlayLump);
		PutLump(data2, 33, chairsLump);
		PutLump(data2, 21, detailLump);
		PutInt(data2, 0xff);
		PutInt(data2, 0);

		if (data1.size() > PRIMTAB_SIZE - CDSECTOR_SIZE)
		{
			printError("D1: DATA1 is too big (%d)!\n", (int)data1.size());
			return 0;
		}

		d1.converted.assign(CDSECTOR_SIZE, 0);
		*(int*)&d1.converted[0] = 37;
		*(int*)&d1.converted[4] = 2040;

		D1_AddSection(d1.converted, 0, data1.data(), (int)data1.size());
		D1_AddSection(d1.converted, 1, pages.data(), (int)pages.size());
		D1_AddSection(d1.converted, 2, data2.data(), (int)data2.size());
		D1_AddSection(d1.converted, 3, spool.data(), (int)spool.size());

		d1.level = level;
		d1.night = night;
	}

	memcpy(cityLumps, &d1.converted[8], sizeof(XYPAIR) * 4);
	return 1;
}

// replacement of file reading for converted level
int D1_ReadSectors(char* addr, int sector, int numSectors)
{
	int offset = sector * CDSECTOR_SIZE;
	int size = (int)d1.converted.size() - offset;

	if (size <= 0)
		return 0;

	if (numSectors < size / CDSECTOR_SIZE)
		size = numSectors * CDSECTOR_SIZE;

	memcpy(addr, &d1.converted[offset], size);
	return 1;
}

//----------------------------------------------------------------------------------
// Music

// Returns song which the city has in Take a Ride of Driver 1.
// That game takes (mission + 3) & 7, the missions are 120..126
int D1_GetMusic(int level, int night)
{
	static const u_char songs[D1_NUM_LEVELS][2] = {
		{ 3, 4 },	// Miami
		{ 5, 6 },	// Frisco
		{ 7, 7 },	// Los Angeles, there is only one
		{ 0, 1 },	// New York
	};

	return songs[level - D1_FIRST_LEVEL][night ? 1 : 0];
}

//----------------------------------------------------------------------------------
// Mission

// Changes loaded mission so it takes place in Driver 1 city
void D1_SetupMission()
{
	if (gWantedD1City < 0 || !D1_IsAvailable(D1_FIRST_LEVEL + gWantedD1City))
		return;

	const D1_CITY& city = d1Cities[gWantedD1City];

	MissionHeader->city = D1_FIRST_LEVEL + gWantedD1City;
	MissionHeader->region = 0;

	MissionHeader->playerStartPosition.x = D1_Scale(city.startPos[0]);
	MissionHeader->playerStartPosition.y = D1_Scale(city.startPos[1]);
	MissionHeader->playerStartRotation = city.startPos[2];

	// textures of Los Angeles are made for the night
	if (gWantedD1City == 2)
		MissionHeader->time = TIME_NIGHT;

	// missions of Driver 2 don't fit here so don't start on foot
	MissionHeader->type &= ~2;

	// chases are recorded for Driver 2 cities
	MissionHeader->route = 0;

	// this city might not have the car
	for (int i = 0; i < 2; i++)
	{
		if (wantedCar[i] >= D1_FIRST_PLAYER_CAR + city.numPlayerCars || wantedCar[i] > 4 && wantedCar[i] < D1_FIRST_PLAYER_CAR)
			wantedCar[i] = D1_FIRST_PLAYER_CAR;
	}

	MissionHeader->playerCarModel = D1_FIRST_PLAYER_CAR;
	MissionHeader->playerCarColour = 0;

	MissionHeader->residentModels[0] = 1;
	MissionHeader->residentModels[1] = 2;
	MissionHeader->residentModels[2] = 3;
	MissionHeader->residentModels[3] = 0;
	MissionHeader->residentModels[4] = D1_FIRST_PLAYER_CAR;
}

//----------------------------------------------------------------------------------
// Cosmetics and denting

// Driver 1 executable name depends on the region of the game
static const char* d1ExeNames[] = {
	"SLES_018.16", "SLUS_008.42", "SLES_018.17", "SLES_018.18", "SLPS_021.64"
};

static bool D1_IsCosmeticsRecord(const short* rec)
{
	const short* w = rec + 32;		// wheel positions

	for (int i = 0; i < 4; i++, w += 4)
	{
		if (abs(w[0]) < 120 || abs(w[0]) > 240 || abs(w[2]) < 200 || abs(w[2]) > 460 || w[1] > -100 || w[1] < -240 || w[3])
			return false;
	}

	return rec[32] == -rec[40] && rec[34] > 0 && rec[42] > 0 && rec[38] < 0;
}

static int D1_FindCosmetics(const D1Buffer& exe)
{
	const int count = 48;

	for (int i = 0x800; i + count * D1_EXE_COS_SIZE <= (int)exe.size(); i += 4)
	{
		int j = 0;
		while (j < count && D1_IsCosmeticsRecord((const short*)&exe[i + j * D1_EXE_COS_SIZE]))
			j++;

		if (j == count)
			return i;
	}

	return -1;
}

static SVECTOR D1_ScaleVector(const SVECTOR& v)
{
	SVECTOR out;
	out.vx = D1_Scale(v.vx);
	out.vy = D1_Scale(v.vy);
	out.vz = D1_Scale(v.vz);
	out.pad = 0;
	return out;
}

static void D1_SetVec(SVECTOR& v, int x, int y, int z)
{
	v.vx = x;
	v.vy = y;
	v.vz = z;
	v.pad = 0;
}

int D1_LoadCosmetics(int level, char* buffer)
{
	XYPAIR lumps[4];

	// needs car models for the sizes
	if (!D1_LoadLevel(level, lumps))
		return 0;

	D1Buffer exe;
	int records = -1;

	for (int i = 0; i < (int)(sizeof(d1ExeNames) / sizeof(d1ExeNames[0])) && records == -1; i++)
	{
		if (D1_ReadFile(d1ExeNames[i], exe))
			records = D1_FindCosmetics(exe);
	}

	if (records == -1)
		printWarning("D1: no car cosmetics found, light and wheel positions are not exact\n");
	else
		records += d1Cities[level - D1_FIRST_LEVEL].cosmeticIndex * D1_EXE_COS_SIZE;

	D1_LUMP d1Lumps[64];
	memset(d1Lumps, 0, sizeof(d1Lumps));
	D1_FindLumps(d1.source.data() + ((const int*)d1.source.data())[2], d1Lumps);

	const int* carOffsets = (const int*)(d1Lumps[28].data + 4);
	const char* carModels = d1Lumps[28].data + 4 + 160;

	int* offsets = (int*)buffer;
	CAR_COSMETICS* cos = (CAR_COSMETICS*)(buffer + 13 * 4);

	for (int i = 0; i < 13; i++, cos++)
	{
		int lumpSlot, record;
		offsets[i] = (int)((char*)cos - buffer);

		if (i >= D1_FIRST_PLAYER_CAR)
		{
			record = i - D1_FIRST_PLAYER_CAR;
			lumpSlot = D1_LUMP_PLAYER_CAR + record;
		}
		else
		{
			static const int slots[8] = { 0, 1, 2, 1, 2, 1, 1, 1 };
			lumpSlot = slots[i];
			record = 5 + lumpSlot;

			if (i == 3 && carTpages[level][3] != -1)
			{
				record = d1Cities[level - D1_FIRST_LEVEL].trafficCar;
				lumpSlot = D1_LUMP_PLAYER_CAR + record;
			}
		}

		if (carOffsets[lumpSlot * 3] < 0)
		{
			lumpSlot = D1_LUMP_PLAYER_CAR;
			record = 0;
		}

		// body size
		const MODEL* model = (const MODEL*)(carModels + carOffsets[lumpSlot * 3]);
		const SVECTOR* verts = (const SVECTOR*)((const char*)model + model->vertices);
		int sx = 0, sy = 0, sz = 0;

		for (int j = 0; j < model->num_vertices; j++)
		{
			sx = MAX(sx, abs(verts[j].vx));
			sy = MAX(sy, abs(verts[j].vy));
			sz = MAX(sz, abs(verts[j].vz));
		}

		sx = D1_Scale(sx);
		sy = D1_Scale(sy);
		sz = D1_Scale(sz);

		memset(cos, 0, sizeof(*cos));

		if (records != -1)
		{
			const SVECTOR* rec = (const SVECTOR*)&exe[records + record * D1_EXE_COS_SIZE];

			cos->headLight = D1_ScaleVector(rec[0]);
			cos->frontInd = D1_ScaleVector(rec[1]);
			cos->backInd = D1_ScaleVector(rec[2]);
			cos->brakeLight = D1_ScaleVector(rec[3]);
			cos->revLight = D1_ScaleVector(rec[4]);
			cos->exhaust = D1_ScaleVector(rec[5]);
			cos->smoke = D1_ScaleVector(rec[6]);
			cos->fire = D1_ScaleVector(rec[7]);

			for (int j = 0; j < 4; j++)
				cos->wheelDisp[j] = D1_ScaleVector(rec[8 + j]);
		}
		else
		{
			D1_SetVec(cos->headLight, sx * 2 / 3, 25, -sz + 10);
			D1_SetVec(cos->frontInd, sx * 3 / 4, 25, -sz + 10);
			D1_SetVec(cos->backInd, sx * 3 / 4, 25, sz - 10);
			D1_SetVec(cos->brakeLight, sx * 2 / 3, 25, sz - 10);
			D1_SetVec(cos->revLight, sx / 2, 25, sz - 10);
			D1_SetVec(cos->exhaust, -sx / 2, 60, sz);
			D1_SetVec(cos->smoke, 0, 7, -sz + 40);
			D1_SetVec(cos->fire, 0, 20, -sz + 40);

			D1_SetVec(cos->wheelDisp[0], sx - 5, 0, sz * 58 / 100);
			D1_SetVec(cos->wheelDisp[1], sx - 5, 0, -sz * 53 / 100);
			D1_SetVec(cos->wheelDisp[2], -sx + 5, 0, sz * 58 / 100);
			D1_SetVec(cos->wheelDisp[3], -sx + 5, 0, -sz * 53 / 100);
		}

		// wheels are attached the other way in Driver 2
		for (int j = 0; j < 4; j++)
			cos->wheelDisp[j].vy = -30;

		D1_SetVec(cos->policeLight, 34, -sy + 3, 0);

		cos->extraInfo = 0x418;
		cos->powerRatio = 4096;
		cos->cbYoffset = 0;
		cos->susCoeff = 4096;
		cos->traction = 4096;
		cos->wheelSize = 50;

		int yb = 10, ym = 90, yt = 160, xr = sx * 65 / 100;

		D1_SetVec(cos->cPoints[0], -sx, yb, -sz);
		D1_SetVec(cos->cPoints[1], sx, yb, -sz);
		D1_SetVec(cos->cPoints[2], -sx, yb, sz);
		D1_SetVec(cos->cPoints[3], sx, yb, sz);
		D1_SetVec(cos->cPoints[4], -sx, ym, -sz);
		D1_SetVec(cos->cPoints[5], sx, ym, -sz);
		D1_SetVec(cos->cPoints[6], -xr, yt, -sz * 35 / 100);
		D1_SetVec(cos->cPoints[7], xr, yt, -sz * 35 / 100);
		D1_SetVec(cos->cPoints[8], -xr, yt, sz * 20 / 100);
		D1_SetVec(cos->cPoints[9], xr, yt, sz * 20 / 100);
		D1_SetVec(cos->cPoints[10], -sx, ym, sz);
		D1_SetVec(cos->cPoints[11], sx, ym, sz);

		// light bar is not a part of the body
		if (lumpSlot == 0)
			sy = MIN(sy, 88);

		D1_SetVec(cos->colBox, sx, sy, sz);
		D1_SetVec(cos->cog, 0, -85, 0);

		cos->twistRateX = 224;
		cos->twistRateY = 224;
		cos->twistRateZ = 1120;
		cos->mass = 4096;
	}

	return 1;
}

int D1_LoadDenting(int level, char* buffer)
{
	const int zones = 6;		// NUM_DAMAGE_ZONES
	const int vertsSize = zones * MAX_DAMAGE_ZONE_VERTS;
	const int polysSize = zones * MAX_DAMAGE_ZONE_POLYS;
	const int modelSize = vertsSize + polysSize + MAX_DAMAGE_LEVELS;

	// player cars, then traffic cars
	const int playerVerts = 4;
	const int civVerts = playerVerts + vertsSize * 5;
	const int playerPolys = civVerts + vertsSize * 4;
	const int civPolys = playerPolys + polysSize * 5;

	D1Buffer file;
	bool valid = D1_ReadFile(d1Cities[level - D1_FIRST_LEVEL].dentingFile, file) &&
		(int)file.size() >= civPolys + polysSize * 4;

	D1_LUMP d1Lumps[64];
	memset(d1Lumps, 0, sizeof(d1Lumps));

	if (d1.level == level)
		D1_FindLumps(d1.source.data() + ((const int*)d1.source.data())[2], d1Lumps);

	const int* carOffsets = (const int*)(d1Lumps[28].data + 4);
	const char* carModels = d1Lumps[28].data ? d1Lumps[28].data + 4 + 160 : NULL;

	int* offsets = (int*)buffer;
	char* dst = buffer + 13 * 4;

	for (int i = 0; i < 13; i++, dst += modelSize)
	{
		static const int civs[8] = { 1, 2, 3, 2, 3, 2, 2, 2 };	// police is first
		bool player = i >= D1_FIRST_PLAYER_CAR;
		int car = player ? i - D1_FIRST_PLAYER_CAR : civs[i];

		if (i == 3 && carTpages[level][3] != -1)
		{
			player = true;
			car = d1Cities[level - D1_FIRST_LEVEL].trafficCar;
		}

		offsets[i] = (int)(dst - buffer);

		// 0xff is the end of zone
		memset(dst, 0xff, modelSize);

		if (valid)
		{
			memcpy(dst, &file[(player ? playerVerts : civVerts) + car * vertsSize], vertsSize);
			memcpy(dst + vertsSize, &file[(player ? playerPolys : civPolys) + car * polysSize], polysSize);
		}

		// player cars have more damage textures
		u_char* levels = (u_char*)dst + vertsSize + polysSize;
		memset(levels, player ? 1 : 0, MAX_DAMAGE_LEVELS);

		// some of polygons don't have damaged texture next to the clean one
		int lumpSlot = player ? D1_LUMP_PLAYER_CAR + car : civs[i] - 1;

		if (!carModels || carOffsets[lumpSlot * 3] < 0 || player && car >= D1_NumPlayerCars(level))
			continue;

		const MODEL* model = (const MODEL*)(carModels + carOffsets[lumpSlot * 3]);
		const u_char* poly = (const u_char*)model + model->poly_block;

		for (int j = 0; j < model->num_polys && j < MAX_DAMAGE_LEVELS; j++)
		{
			int type = poly[0] & 31;
			int uv = type == 6 || type == 7 || type == 22 || type == 23 ? 12 : 8;

			if (d1PolySizes[type] == 0)
				break;

			if (type >= 4 && type <= 7 || type >= 20)
			{
				bool noTexture = !D1_IsCarPage(level, poly[1]);

				for (int k = 0; k < ((type & 1) ? 4 : 3); k++)
					noTexture |= poly[uv + k * 2] > 127;

				if (noTexture)
					levels[j] = 2;
			}

			poly += d1PolySizes[type];
		}
	}

	return 1;
}

//----------------------------------------------------------------------------------
// Area models and textures

// Unpacks what is visible from the cell to 21x21 table as Driver 2 has it.
// Only the police uses it, the map is drawn by distance
void D1_GetVisSet(int cellx, int cellz, char* out)
{
	const int size = 21, d1Size = 19;

	memset(out, 1, size * size);

	cellx -= d1.shiftX;
	cellz -= d1.shiftZ;

	int rx = cellx / D1_REGION_SIZE;
	int rz = cellz / D1_REGION_SIZE;

	if (cellx < 0 || cellz < 0 || rx >= d1.regionsAcross || rz >= d1.regionsDown)
		return;

	const Spool& rec = d1.spool[rx + rz * d1.regionsAcross];

	int numSectors = rec.roadm_size + rec.roadh_size + rec.cell_data_size[0] + rec.cell_data_size[1] + rec.cell_data_size[2];
	int start = ((const int*)d1.source.data())[8] + (rec.offset + numSectors) * CDSECTOR_SIZE;
	int tableSize = rec.pvs_size * CDSECTOR_SIZE;

	if (tableSize < D1_REGION_CELLS * 4 || start + tableSize > (int)d1.source.size())
		return;

	const char* table = &d1.source[start];
	int offset = ((const int*)table)[cellx % D1_REGION_SIZE + cellz % D1_REGION_SIZE * D1_REGION_SIZE] & 0x3fffffff;

	if (offset == 0)
		return;

	const u_char* src = (const u_char*)table + offset;
	const u_char* end = (const u_char*)table + tableSize;
	int num = 0;

	memset(out, 0, size * size);

	// count of visible cells, then count of bytes with bits
	while (num < d1Size * d1Size && src < end)
	{
		for (int i = *src++ * 8; i > 0 && num < d1Size * d1Size; i--, num++)
			out[num % d1Size + 1 + (num / d1Size + 1) * size] = 1;

		if (num >= d1Size * d1Size || src >= end)
			break;

		for (int i = *src++; i > 0 && src < end; i--, src++)
		{
			for (int j = 0; j < 8 && num < d1Size * d1Size; j++, num++)
				out[num % d1Size + 1 + (num / d1Size + 1) * size] = *src >> j & 1;
		}
	}
}

static int D1_AreaOfCell(int cellx, int cellz, int loadedArea, bool first, bool* found)
{
	int rx = cellx / D1_REGION_SIZE;
	int rz = cellz / D1_REGION_SIZE;

	*found = false;

	if (cellx < 0 || cellz < 0 || rx >= d1.regionsAcross || rz >= d1.regionsDown)
		return -1;

	const Spool& rec = d1.spool[rx + rz * d1.regionsAcross];

	if (rec.super_region != 0xFF)
	{
		*found = true;
		return first ? rec.super_region : -1;
	}

	cellx -= rx * D1_REGION_SIZE;
	cellz -= rz * D1_REGION_SIZE;

	const int boundary = 15;

	for (int i = 0; i < rec.num_connected_areas && i < 2; i++)
	{
		int area = rec.connected_areas[i] & 0x3f;

		if (area == loadedArea)
			continue;

		switch (rec.connected_areas[i] >> 6)
		{
		case 0:
			*found = cellz > D1_REGION_SIZE - boundary;
			break;
		case 1:
			*found = cellx > D1_REGION_SIZE - boundary;
			break;
		case 2:
			*found = cellz < boundary;
			break;
		case 3:
			*found = cellx < boundary;
			break;
		}

		if (*found)
			return area;
	}

	return -1;
}

// Returns area which has to be loaded at the position or -1 if it doesn't change
int D1_FindArea(int cellx, int cellz, int loadedArea)
{
	bool found;
	int area;

	cellx -= d1.shiftX;
	cellz -= d1.shiftZ;

	area = D1_AreaOfCell(cellx, cellz, loadedArea, loadedArea == -1, &found);

	if (found || loadedArea != -1)
		return area;

	// find the closest one
	int best = 0x7fffffff;

	for (int i = 0; i < (int)d1.spool.size(); i++)
	{
		if (d1.spool[i].super_region == 0xFF)
			continue;

		int dx = i % d1.regionsAcross * D1_REGION_SIZE + D1_REGION_SIZE / 2 - cellx;
		int dz = i / d1.regionsAcross * D1_REGION_SIZE + D1_REGION_SIZE / 2 - cellz;
		int dist = dx * dx + dz * dz;

		if (dist < best)
		{
			best = dist;
			area = d1.spool[i].super_region;
		}
	}

	return area;
}

//----------------------------------------------------------------------------------
// Road surfaces

static bool D1_PointInPoly(const D1_SURFPOLY* poly, int x, int z)
{
	const XYPAIR* p = poly->pt;

	if (poly->numVerts == 4)
	{
		// boxes. Third point is opposite to the first one
		return x >= MIN(p[0].x, p[2].x) && x <= MAX(p[0].x, p[2].x) &&
			z >= MIN(p[0].y, p[2].y) && z <= MAX(p[0].y, p[2].y);
	}

	for (int i = 0; i < 3; i++)
	{
		const XYPAIR& a = p[i];
		const XYPAIR& b = p[(i + 1) % 3];

		if ((x - a.x) * (b.y - a.y) - (z - a.y) * (b.x - a.x) < 0)
			return false;
	}

	return true;
}

// planes are referenced for short time only
#define D1_NUM_PLANES	1024

static sdPlane d1Planes[D1_NUM_PLANES];
static int d1NextPlane = 0;

static sdPlane* D1_MakePlane(int surface, double height, double gx, double gz, int px, int pz)
{
	sdPlane* plane = &d1Planes[d1NextPlane];
	d1NextPlane = (d1NextPlane + 1) % D1_NUM_PLANES;

	plane->surface = surface;

	if (gx == 0.0 && gz == 0.0)
	{
		plane->a = 0;
		plane->b = 16384;
		plane->c = 0;
		plane->d = (int)floor(0.5 - height);
		return plane;
	}

	double len = 16383.0 / sqrt(gx * gx + gz * gz + 1.0);

	plane->a = (short)(-gx * len);
	plane->b = (short)len;
	plane->c = (short)(-gz * len);

	// see sdHeightOnPlane
	int lx = (px - 512 & 0xffff) + 512;
	int lz = (pz - 512 & 0xffff) + 512;

	plane->d = (int)floor(0.5 - height - (plane->a * (double)lx + plane->c * (double)lz) / plane->b);

	return plane;
}

sdPlane* D1_GetCell(VECTOR* pos)
{
	const double toD1 = (double)D1_TILE_SIZE / D2_TILE_SIZE;
	const double toD2 = (double)D2_TILE_SIZE / D1_TILE_SIZE;

	int px = (int)floor(pos->vx * toD1);
	int pz = (int)floor(pos->vz * toD1);

	int x = d1.unitXMid + px;
	int z = d1.unitZMid - (pz - D1_TILE_SIZE / 2);

	int cx = x / D1_TILE_SIZE;
	int cz = z / D1_TILE_SIZE;

	int pitch = d1.regionsAcross * D1_REGION_TILES;
	int rows = d1.regionsDown * D1_REGION_TILES;

	if (x < 0 || z < 0 || cx >= pitch || cz >= rows || cx >= d1.tilesAcross || cz >= d1.tilesDown)
		return GetSeaPlane();

	u_int info = d1.tiles[cz * pitch + cx];
	int type = info >> 16 & 0x3ff;
	int h = (short)(info & 0xfff8);
	u_int flags = d1.modelFlags[type];

	if (flags & 0x80)
		return D1_MakePlane(SURF_DEEPWATER, -h * toD2 - 100, 0.0, 0.0, 0, 0);

	int surface = (flags & 0x40000000) ? SURF_GRASS : SURF_CONCRETE;
	int road = d1.roads[cz * pitch + cx];

	if (road < D1_ROAD_JUNCTION)
		surface = road + 32;
	else if (road < D1_ROAD_PAVEMENT)
		surface = (D2_ID_JUNCTION | road & 0x1fff) + 32;
	else if (road == D1_ROAD_PAVEMENT && surface == SURF_CONCRETE)
		surface = D2_SURF_PAVEMENT;

	int rx = x % D1_TILE_SIZE - D1_TILE_SIZE / 2;
	int rz = z % D1_TILE_SIZE - D1_TILE_SIZE / 2;

	const D1_SURFINFO* surf = type < D1_MAX_SURF_TYPES ? d1.surfaces[type] : NULL;

	if (surf)
	{
		bool turned = (info & 0x40000000) != 0;
		int sign = (info & 0x80000000) ? -1 : 1;

		x = (turned ? rz : rx) * sign;
		z = (turned ? rx : -rz) * sign;

		const D1_SURFPOLY* poly = (const D1_SURFPOLY*)(surf + 1);

		for (int i = 0; i < surf->numPolys; i++, poly++)
		{
			if (!D1_PointInPoly(poly, x, z))
				continue;

			double nx = poly->nx / 4096.0 * sign;
			double nz = poly->nz / 4096.0 * sign;

			double height = (x * nx + z * nz) * sign - poly->d - h;

			// world z axis goes against the rows of the road map
			double gx = turned ? nz : nx;
			double gz = turned ? -nx : nz;

			return D1_MakePlane(surface, height * toD2, gx, gz, pos->vx, pos->vz);
		}
	}

	// the pier of San Francisco
	if (d1.level == D1_FIRST_LEVEL + 1 &&
		px > -0x543A8 && px < -0x50334 && pz <= 0x412F7 && pz > 0x3D284)
		h = 1500;

	return D1_MakePlane(surface, -h * toD2, 0.0, 0.0, 0, 0);
}

int D1_RoadInCell(VECTOR* pos)
{
	sdPlane* plane = D1_GetCell(pos);

	if (plane->surface < 32)
		return -1;

	pos->vy = sdHeightOnPlane(pos, plane) + 256;
	return plane->surface - 32;
}

#endif // PSX
