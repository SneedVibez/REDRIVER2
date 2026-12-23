#ifndef DENTING_H
#define DENTING_H


extern void InitialiseDenting(); // 0x0003B1C0
extern void LoadDenting(int level); // 0x0003B1F0

extern void DentCar(CAR_DATA *cp); // 0x0003A310
extern void CreateDentableCar(CAR_DATA *cp); // 0x0003A6E4

#ifndef PSX
// [A] improved visual damage
extern int gImprovedDamage;

extern int gDentLog;

// offset (model axes) and angles (4096 is a full turn) of a wheel bent by the hits
struct CAR_WHEEL_BEND
{
	short ox, oz, toe, camber, wobble;
};

extern void AddCarDent(CAR_DATA* cp, int door, int up, int nose, const short* damageBefore, const int* pushWorld = NULL, int speed = 0);
extern void SetCarDentPush(const int* pushWorld);
extern const CAR_WHEEL_BEND* GetCarWheelBend(CAR_DATA* cp);
extern void GetCarBodyShift(CAR_DATA* cp, int vx, int vy, int vz, SVECTOR* out);
extern void SetCarBodyShiftOff(CAR_DATA* cp, int off);
extern void CopyCarDents(int from, int to);
extern void ClearCarDents(int carId);
extern void SwapCarDents(int carA, int carB);
extern SVECTOR* GetDentedCarNormals(CAR_DATA* cp);
#endif

extern void InitHubcap(); // 0x0003A874
extern void HandlePlayerHubcaps(int playerId);
extern void MoveHubcap(); // 0x0003AB4C

extern void SetupSpecDenting(char *loadbuffer); // 0x0003B240


#endif
