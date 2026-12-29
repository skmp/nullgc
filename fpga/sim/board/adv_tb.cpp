//adv_sim : crl_de10_adv (docs/fpga/BOARD.md 9) : its I2C lines decoded (start , stop , a bit on scl's rising edge)
//over two passes : every write 3 bytes (0x72 , register , value) in the table's order , sda moving only while scl is
//low but in a start or stop , scl high and low each >= 4.7 us (50 MHz) , the passes 2^26 clocks apart
//then mode switches (the clock's sequencer the bench's : sw up , off awaited , the mode moved , sw down) at random places of
//a pass or between them : the write under way ends , the next one is the power down (0x41 0x50) , nothing after it till sw is
//down , then the whole table of the new mode at once ; the passes 2^26 clocks apart from there
//no signal (en_a low) : the power down first after the reset , before anything else , and again every 2^26 clocks ; taken away and
//given back at random places (sw or not) as a switch ; w/o a signal and w/o a switch the power down is followed by the four registers
//that 15 kHz (480p , 576p) leaves unlike their reset values , at once , all four (np_v) , the part down ; 15 kHz's vic when prog_a moves : a pass w/ it at once
//  adv_sim [-v]
#include "Vcrl_de10_adv.h"
#include "tb.h"
#include <vector>

typedef Vcrl_de10_adv V;

static const u16 tab[] = { 0x4110, 0xD6C0, 0x9803, 0x9AE0, 0x9C30, 0x9D61, 0xA2A4, 0xA3A4, 0xE0D0, 0xF900, 0x1520,
                           0x1630, 0x1702, 0x1846, 0xAF06, 0x5500, 0x0100, 0x0218, 0x0300, 0x0A00, 0x1402, 0x5600, 0x3B00, 0x3C00, 0x5700 };
//480p's and 576p's (m 1 , 2) : 4:3 , the vic given : 2 , 17 ; 15 kHz (3 , 4) : 480i 6 , 240p 8 , 576i 21 , 288p 23 , the pixels twice , full range
static u16 entry(u32 i, u32 m, u32 p)
{
	if (m)
		switch (tab[i])
		{
		case 0x1702:
			return 0x1700;
		case 0x5600:
			return 0x5618;
		case 0x3B00:
			return m > 2 ? 0x3B42 : 0x3B40;
		case 0x3C00:
			return 0x3C00 | (m == 1 ? 2 : m == 2   ? 17
			                              : m == 3 ? 6 + 2 * p
			                                       : 21 + 2 * p);
		case 0x5700:
			return m > 2 ? 0x5708 : 0x5700;
		}
	return tab[i];
}
static const u16 np_v[] = { 0x5600, 0x3B00, 0x3C00, 0x5700 };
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
	v->en_a = 0;
	u32 pr = 0, npr = 0, ens = 0, dn = 0;//prog_a , as the table under way has it
	u64 dn_at[3] = {};
	bool boot = true;
	u32 np = 4, npn = 0;//the reset values : the next one , whole rounds
	bool npw = false;//the write under way began w/ the part down
	u32 bits = 0, nb = 0, w = 0, nw = 0, passes = 0;
	u64 edge = 0, pass_at[3] = { 0, 0, 0 };
	std::vector<u8> by;
	u64 n = (2ull << 26) + 400000;
	//the switches , from the third pass on : 0 none , 1 asked , 2 powered down (a while more)
	tb_rng r(a.seed);
	const u32 nsw = 60;
	u32 m = 0, st = 0, sws = 0;
	u64 at = n, asked = 0, off_at = 0, last = 0;
	bool late = false, two = false;
	//no signal for two rounds , then the passes from the first one on
	const u64 b0 = (2ull << 26) + 100000;
	n += b0 + 45000000 + (1ull << 26) + 400000;
	at += b0;
	for (u64 c = 0; c < n; c++)
	{
		if (c == b0)
		{
			if (np != 4 || npn != 3)
				fail("the reset values not written after each power down");
			if (dn != 3 || dn_at[0] > 20000 || dn_at[1] - dn_at[0] < (1ull << 26) - 100 || dn_at[2] - dn_at[1] != 1ull << 26 || !v->off)
				fail("not powered down at once and every 2^26 clocks w/o a signal");
			v->en_a = 1;
			boot = false;
		}
		if (sws < nsw || st)
		{
			if (!st && t.clk >= at)
			{
				//(the signal taken away before the switch , w/ it , or alone)
				const u32 k = r.u32n(3);
				v->sw = k != 0;
				v->en_a = k == 1;
				ens += k != 1;
				st = 1;
				asked = t.clk;
			}
			//(en_a through its synchronizer : what it says is known 3 clocks on)
			else if (st == 1 && v->off && (v->sw || t.clk - asked > 6))
			{
				st = 2;
				if (t.clk - asked > 2 * 29 * 500 + 10)
					fail("not powered down within two writes");
				if ((in && !npw) || w)
					fail("off in the middle of something");
				off_at = t.clk + 40 + r.u32n(200);
				if (!v->sw)
					off_at = t.clk + r.u32n(300000);
				else
					m = r.pct(80) ? (m + 1 + r.u32n(4)) % 5 : m;
				v->mode = m ? 2 * m - 1 : 0;
				if (r.pct(50))
					v->prog_a = npr = npr ^ 1;
			}
			else if (st == 2 && t.clk >= off_at)
			{
				v->sw = 0;
				v->en_a = 1;
				st = 0;
				sws++;
				late = true;
				last = t.clk;
				//in the next pass , or after it (a pass : 24 writes of 14500 clocks)
				at = t.clk + (r.pct(20) ? r.u32n(4) : r.u32n(600000));
			}
		}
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
				npw = v->off;
				//(one that was starting when it was asked goes on , all four)
				if (v->sw && npw && (!np || np > 3) && t.clk - asked > 135)
					fail("a write while powered down for a switch");
				if (w % n_tab == 0)
					pr = npr;
				if (late && !npw && t.clk - last > 135)
					fail("the table not written right after a switch");
				if (sws == nsw && !st && w == 0 && !npw)
				{
					if (late)
						late = false;
					else if (t.clk - last > (1ull << 26) + 135 || t.clk - last < (1ull << 26) - 10)
						fail("the pass after a switch not 2^26 clocks from it");
					else
						two = true;
				}
				if (!npw)
					late = false;
				if (w % n_tab == 0 && !boot && !st && !npw)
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
				//(the write under way when sw came is the table's still)
				bool pd = (st == 1 || boot) && by.size() == 3 && by[1] == 0x41 && by[2] == 0x50;
				const bool z = npw && !pd;
				u16 e = pd ? 0x4150 : z ? np_v[np & 3]
				                        : entry(w % n_tab, m, pr);
				if (z && np > 3)
					fail("a write while powered down");
				if (by.size() != 3 || by[0] != 0x72 || by[1] != e >> 8 || by[2] != (e & 0xFF))
					fail("write not the table's");
				if (a.verbose)
					printf("%02X %02X %02X\n", by.size() > 0 ? by[0] : 0, by.size() > 1 ? by[1] : 0,
					       by.size() > 2 ? by[2] : 0);
				if (boot && pd && dn < 3)
					dn_at[dn++] = t.clk;
				else if (boot && !z)
					fail("a write but the power down w/o a signal");
				if (pd)
					np = 0;
				else if (z && ++np == 4)
					npn++;
				//(the signal back in the middle of them : the table right after the last)
				if (z && late)
					last = t.clk + 250;//(the stop's second half)
				w = pd ? 0 : z ? w
				               : w + 1;
				nw++;
				if (w == n_tab)
					w = 0;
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
	if (sws != nsw || !two)
		fail("the switches not done , or no pass 2^26 clocks after the last");
	if (npn < 10)
		fail("the reset values hardly ever written");
	if (passes < 3 || nw < 2 * n_tab)
		fail("fewer than two passes");
	else if (pass_at[1] - pass_at[0] != 1ull << 26 || pass_at[2] - pass_at[1] != 1ull << 26)
		fail("passes not 2^26 clocks apart");
	printf("adv_sim: %u writes , %u passes , %u switches : %u failures\n", nw, passes, sws, fails);
	return fails != 0;
}
