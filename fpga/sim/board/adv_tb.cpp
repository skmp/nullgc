//adv_sim : crl_de10_adv (docs/fpga/BOARD.md 9) : its I2C lines decoded (start , stop , a bit on scl's rising edge)
//over two passes : every write 3 bytes (0x72 , register , value) in the table's order , sda moving only while scl is
//low but in a start or stop , scl high and low each >= 4.7 us (50 MHz) , the passes 2^26 clocks apart
//  adv_sim [-v]
#include "Vcrl_de10_adv.h"
#include "tb.h"
#include <vector>

typedef Vcrl_de10_adv V;

static const u16 tab[] = { 0x4110, 0xD6C0, 0x9803, 0x9AE0, 0x9C30, 0x9D61, 0xA2A4, 0xA3A4, 0xE0D0, 0xF900, 0x1520,
                           0x1630, 0x1702, 0x1846, 0xAF06, 0x5500, 0x0100, 0x0218, 0x0300, 0x0A00, 0x1402 };
static const u32 n_tab = sizeof(tab) / sizeof(tab[0]);

int main(int argc, char** argv)
{
	tb_args a;
	if (!tb_parse(&a, argc, argv))
		return 2;
	tb<V> t;
	V* v = t.v;
	u32 fails = 0;
	auto fail = [&](const char* m) {
		if (fails++ < 10)
			printf("adv_sim: clock %llu : %s\n", (unsigned long long)t.clk, m);
	};
	int scl = 1, sda = 1;
	bool in = false;
	u32 bits = 0, nb = 0, w = 0, passes = 0;
	u64 edge = 0, pass_at[3] = { 0, 0, 0 };
	std::vector<u8> by;
	u64 n = (2ull << 26) + 400000;
	for (u64 c = 0; c < n; c++)
	{
		t.tick();
		int s = !v->scl_lo, d = !v->sda_lo;
		if (s != scl)
		{
			if (t.clk - edge < 235 && in)
				fail("scl high or low under 4.7 us");
			edge = t.clk;
		}
		if (d != sda && s && scl)
		{
			if (!d)
			{
				//start
				if (in)
					fail("start inside a write");
				in = true;
				by.clear();
				bits = nb = 0;
				if (w % n_tab == 0)
				{
					if (passes < 3)
						pass_at[passes] = t.clk;
					passes++;
				}
			}
			else
			{
				//stop
				if (!in)
					fail("stop outside a write");
				in = false;
				u16 e = tab[w % n_tab];
				if (by.size() != 3 || by[0] != 0x72 || by[1] != e >> 8 || by[2] != (e & 0xFF))
					fail("write not the table's");
				if (a.verbose)
					printf("%02X %02X %02X\n", by.size() > 0 ? by[0] : 0, by.size() > 1 ? by[1] : 0,
					       by.size() > 2 ? by[2] : 0);
				w++;
			}
		}
		else if (d != sda && s && !scl)
			fail("sda moved w/ scl rising");
		if (s && !scl && in)
		{
			bits = bits << 1 | (u32)d;
			if (++nb == 9)
			{
				if (!(bits & 1))
					fail("an ACK slot not released");
				by.push_back((u8)(bits >> 1));
				bits = nb = 0;
			}
		}
		scl = s;
		sda = d;
	}
	if (passes < 3 || w < 2 * n_tab)
		fail("fewer than two passes");
	else if (pass_at[1] - pass_at[0] != 1ull << 26 || pass_at[2] - pass_at[1] != 1ull << 26)
		fail("passes not 2^26 clocks apart");
	printf("adv_sim: %u writes , %u passes : %u failures\n", w, passes, fails);
	return fails != 0;
}
