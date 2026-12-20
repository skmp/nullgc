//gold_cmp a.ngv b.ngv : the command streams of two golden vector files (GOLDEN.md) the same : their CMD and DDR records in
//file order , word for word . the rest (INIT , MEM , SEGINFO , the checks , END) is what the writer adds : the clipper
//backend's tape (--clipper-io tape:) vs the recorder's (--gx-golden) of the same run (docs/de10/BACKEND.md)
//  exit 0 the same , 1 they differ (the first difference printed) , 2 a file can't be read
#include "gold_read.h"
#include <string.h>

static const char* P = "gold_cmp";

//the next CMD or DDR record , false at the end
static bool next(gold_file* g, gold_rec* r, uint32_t* n)
{
	while (gold_next(g, r))
		if (r->type == GV_CMD || r->type == GV_DDR)
		{
			(*n)++;
			return true;
		}
	return false;
}

int main(int argc, char** argv)
{
	if (argc != 3)
	{
		fprintf(stderr, "usage: %s a.ngv b.ngv\n", P);
		return 2;
	}
	gold_file a, b;
	if (!gold_open(&a, argv[1]))
	{
		gold_open_err(&a, P, argv[1]);
		return 2;
	}
	if (!gold_open(&b, argv[2]))
	{
		gold_open_err(&b, P, argv[2]);
		return 2;
	}
	uint32_t na = 0, nb = 0, ncmd = 0, nddr = 0;
	int rc = 0;
	for (;;)
	{
		gold_rec ra, rb;
		bool ha = next(&a, &ra, &na), hb = next(&b, &rb, &nb);
		if (!ha || !hb)
		{
			if (ha != hb)
			{
				printf("%s: %s ends first (after %u CMD / DDR records)\n", P, ha ? argv[2] : argv[1], ha ? nb : na);
				rc = 1;
			}
			break;
		}
		if (ra.type != rb.type || ra.n != rb.n || memcmp(ra.w, rb.w, ra.n * 4))
		{
			uint32_t k = 0;
			while (k < ra.n && k < rb.n && ra.w[k] == rb.w[k])
				k++;
			printf("%s: CMD / DDR record %u differs : %s %u words vs %s %u words , word %u : %08X vs %08X\n", P, na,
			       gold_name(ra.type), ra.n, gold_name(rb.type), rb.n, k, k < ra.n ? ra.w[k] : 0, k < rb.n ? rb.w[k] : 0);
			rc = 1;
			break;
		}
		ncmd += ra.type == GV_CMD;
		nddr += ra.type == GV_DDR;
	}
	if (a.err || b.err)
	{
		printf("%s: %s ends inside a record\n", P, a.err ? argv[1] : argv[2]);
		rc = 1;
	}
	gold_close(&a);
	gold_close(&b);
	if (!rc)
		printf("%s: %u CMD , %u DDR records , the same\n", P, ncmd, nddr);
	return rc;
}
