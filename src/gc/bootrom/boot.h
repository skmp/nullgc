#pragma once
#include "types.h"

//boot ("no bios" hle ipl) , no nintendo code or data : the ipl's observable results are rebuilt here
//gc_reset : bootrom_fakeboot , the low memory os globals every boot has
//then bootrom_boot :
//  dol  : load it , the cpu state the ipl leaves , jump to its entry
//arena lo (0x30) stays 0 like a retail boot leaves it : sdk os init then takes the linker's arena start ,
//which sits above the stacks the sdk places after the bss (not in the dol header , a bss end based value
//would put the heap on the stack)
//  disc : disc id , bi2 and fst into memory like the ipl does , the apploader to 0x81200000 , then the cpu
//         runs a small runner (BOOT_STUB) that calls the apploader entry/init/main/close , does the reads
//         main asks for through the real di registers , and jumps to the entry close returns

//os globals in low memory (offsets from 0x80000000)
//left 0 on purpose : debugger flag/exception mask/hook (0x40-0x60 , no debugger) , the os context and
//interrupt masks (0xC0-0xC8) , logical context and thread queue / current thread (0xD4-0xE4) (the title's
//os init sets them) , debug monitor (0xE8/0xEC) ; tv mode and aram size (0xCC/0xD0) are set (below)
//the exception vectors (0x100-0x1800) : cleared , then sc and dec (boot.cpp , a retail boot was seen
//taking a system call in its apploader before any handler of its own was in)
#define OSG_DISC_ID 0x00//0x20 bytes , the start of the disc header
#define OSG_DISC_MAGIC 0x1C//in the disc id , gamecube disc magic
#define OSG_BOOT_MAGIC 0x20
#define OSG_VERSION 0x24
#define OSG_MEM_SIZE 0x28
#define OSG_CONSOLE 0x2C
#define OSG_ARENA_LO 0x30
#define OSG_ARENA_HI 0x34
#define OSG_FST 0x38
#define OSG_FST_MAX 0x3C
#define OSG_TV_MODE 0xCC
#define OSG_ARAM_SIZE 0xD0
#define OSG_SIM_MEM 0xF0
#define OSG_BI2 0xF4
#define OSG_BUS_CLOCK 0xF8
#define OSG_CPU_CLOCK 0xFC

#define BOOT_MAGIC_NORMAL 0x0D15EA5E//a normal (non jtag) boot
#define BOOT_VERSION 1
#define BOOT_MEM_SIZE 0x01800000
#define BOOT_CONSOLE_RETAIL 0x00000003//retail unit , hw revision 3
#define BOOT_ARAM_SIZE 0x01000000
#define BOOT_BUS_CLOCK 162000000
#define BOOT_CPU_CLOCK 486000000
#define BOOT_MEM_TOP 0x81800000
#define BOOT_TV_NTSC 0
#define BOOT_TV_PAL 1
#define BOOT_VEC_START 0x100//exception vectors , cleared by the boot , then the ones it fills (boot.cpp)
#define BOOT_VEC_END 0x1800

//disc layout (gcm)
#define GCM_MAGIC 0xC2339F3D//at 0x1C
#define GCM_HDR_SIZE 0x440
#define GCM_DOL_OFS 0x420
#define GCM_FST_OFS 0x424
#define GCM_FST_SIZE 0x428
#define GCM_FST_MAX 0x42C
#define GCM_BI2 0x440//bi2 , 0x2000 bytes
#define GCM_BI2_SIZE 0x2000
#define GCM_BI2_REGION 0x18//in bi2 : 0 japan , 1 america , 2 europe (pal)
#define GCM_APPLOADER 0x2440//0x20 byte header : date[0x10] , entry , size , trailer size , then the code
#define GCM_APP_ENTRY 0x10
#define GCM_APP_SIZE 0x14
#define GCM_APP_TRAILER 0x18
#define GCM_APP_HDR_SIZE 0x20

//where the hle ipl puts things (the real ipl lives at 0x81300000 , apploaders stay clear of it)
#define BOOT_APPLOADER 0x81200000//apploader code , up to BOOT_STUB
#define BOOT_STUB 0x81300000//runner code
#define BOOT_STUB_DATA (BOOT_STUB + 0x200)//runner variables , BSD_*
#define BOOT_STUB_STACK 0x81380000
#define BOOT_BI2_ADDR (BOOT_MEM_TOP - GCM_BI2_SIZE)//fst right below it , arena hi below that
#define BOOT_LOW_LIMIT 0x81400000//the fst may not reach down to the runner

//runner variables (u32 , offsets in BOOT_STUB_DATA)
#define BSD_INIT 0x00//apploader init/main/close , written by its entry
#define BSD_MAIN 0x04
#define BSD_CLOSE 0x08
#define BSD_ENTRY 0x0C//apploader entry (hle side)
#define BSD_REPORT 0x10//report function passed to init (a blr)
#define BSD_DST 0x14//main's read request
#define BSD_LEN 0x18
#define BSD_OFS 0x1C
#define BSD_GAME 0x20//entry returned by close
#define BSD_READS 0x24//reads done
#define BSD_FAIL 0x28//1 : a read failed , the runner stopped ('b .')

//builds the runner at BOOT_STUB , returns the word count
u32 boot_stub_build(u32* code, u32 max);

//gc_reset : the low memory os globals and the state the ipl leaves
void bootrom_fakeboot();
//after gc_reset : boots gc_cfg.dol_file , or the disc (di_insert'ed) when there is no dol ,
//loads it , points the cpu at its entry , false (after printing why) if it can't
bool bootrom_boot();
//the msr/hid/bat state the ipl leaves (after a cpu reset)
void boot_cpu_state();

//dol header
#define DOL_OFS 0x00//18 file offsets , 7 text then 11 data
#define DOL_ADDR 0x48
#define DOL_SIZE 0x90
#define DOL_BSS 0xD8
#define DOL_BSS_SIZE 0xDC
#define DOL_ENTRY 0xE0
#define DOL_HDR_SIZE 0x100
u32 boot_be32(const u8* p);
//highest end of the sections and the bss , 0 if none
u32 dol_top(const u8* hdr);
//parses the dol header , bss cleared , then 7 text + 11 data sections , top = dol_top
bool LoadDol(const char* filename, u32* entry = 0, u32* top = 0);
