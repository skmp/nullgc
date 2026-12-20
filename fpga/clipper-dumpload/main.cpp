//clipper-dumpload on the board (dumpload.cpp , README.md)
#include "clipper.h"

int main(int argc, char** argv)
{
	setvbuf(stdout, 0, _IOLBF, 0);
	return dumpload_main(argc, argv, 0);
}
