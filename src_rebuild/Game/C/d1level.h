#ifndef D1LEVEL_H
#define D1LEVEL_H

// [A] Driver 1 cities inside the Driver 2 engine
//
// GameLevel 0..3 are the Driver 2 cities, 4..7 are Miami, San Francisco,
// Los Angeles and New York of Driver 1.
// The level is converted into Driver 2 format and scale while it is being loaded.

#define D1_FIRST_LEVEL			4
#define D1_NUM_LEVELS			4

// number of player cars in Driver 1 cities (New York has one more)
#define D1_FIRST_PLAYER_CAR		8

extern int gWantedD1City;		// -1 = none, 0..3 = Driver 1 city to start instead of the mission's one

extern int D1_IsAvailable(int level);

extern int D1_LoadLevel(int level, XYPAIR* cityLumps);
extern int D1_ReadSectors(char* addr, int sector, int numSectors);

extern void D1_UnpackOverlayMap(char* lump, char* tiles, int width, int height);

extern int D1_LoadFileSeg(const char* name, char* addr, int offset, int size);

extern int D1_GetMusic(int level, int night);

extern void D1_SetupMission();
extern int D1_NumPlayerCars(int level);

extern int D1_LoadCosmetics(int level, char* buffer);
extern int D1_LoadDenting(int level, char* buffer);

extern void D1_GetVisSet(int cellx, int cellz, char* out);
extern int D1_FindArea(int cellx, int cellz, int loadedArea);

extern sdPlane* D1_GetCell(VECTOR* pos);
extern int D1_RoadInCell(VECTOR* pos);

#endif // D1LEVEL_H
