#pragma once
#include "mdl_suc.h"
#include <vector>

//the triangles of a program (su_rec : nullGC_headless w/ the sw backend's draw and op recorded) , made at test time ,
//never committed . a file of the host's structs : SUV_DRAW , gx_rs , n , n x 3 vertices of suv_floats() ; SUV_COPY , xfb or not
#define SUV_MAGIC 0x31565553
#define SUV_DRAW 1
#define SUV_COPY 2
static INLINE u32 suv_floats(const gx_rs* rs)
{
	return 4 + rs->ncol * 4 + rs->ntex * 3;
}

struct suv_ev
{
	u32 type;
	bool xfb;
	gx_rs rs;
	std::vector<gx_tri> t;
};
//false : the end of the file , *bad : it isn't one or ends inside an event
bool suv_next(FILE* f, suv_ev* e, bool* bad);
FILE* suv_open(const char* path);

//a frame's worth of what the encoder writes , now and w/ compact prims (su_stat.cpp)
int suv_stat(const char* path);
