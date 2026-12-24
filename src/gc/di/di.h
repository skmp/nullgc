#pragma once
#include "types.h"
#include "di_state.h"

//di : dvd interface , 0xCC006000 , 32 bit regs
//interrupt : PI_INT_DI , level = (DISR status & mask) | (DICVR status & mask)
//no disc by default (cover open) , --disc image.gcm : raw gcm image , read on demand (never loaded whole)
//commands complete through the scheduler , the data is moved when the command completes

//register offsets
#define DI_SR 0x00
#define DI_CVR 0x04
#define DI_CMDBUF0 0x08
#define DI_CMDBUF1 0x0C
#define DI_CMDBUF2 0x10
#define DI_MAR 0x14
#define DI_LENGTH 0x18
#define DI_CR 0x1C
#define DI_IMMBUF 0x20
#define DI_CFG 0x24

//DISR : status bits are write 1 to clear , each mask is the bit below its status
#define DI_SR_BRK 0x01//write 1 : break the command in flight
#define DI_SR_DEINTMASK 0x02
#define DI_SR_DEINT 0x04//device error
#define DI_SR_TCINTMASK 0x08
#define DI_SR_TCINT 0x10//transfer complete
#define DI_SR_BRKINTMASK 0x20
#define DI_SR_BRKINT 0x40//break complete
#define DI_SR_MASKS (DI_SR_DEINTMASK | DI_SR_TCINTMASK | DI_SR_BRKINTMASK)
#define DI_SR_INTS (DI_SR_DEINT | DI_SR_TCINT | DI_SR_BRKINT)

//DICVR
#define DI_CVR_OPEN 0x01//cover open (or no disc) , read only
#define DI_CVR_INTMASK 0x02
#define DI_CVR_INT 0x04//cover state changed , write 1 to clear

//DICR
#define DI_CR_TSTART 0x01//start , reads 1 until the command completes
#define DI_CR_DMA 0x02//0 = immediate (DIIMMBUF)
#define DI_CR_RW 0x04//1 = write to the drive

//DIMAR/DILENGTH : 32 byte units , physical
#define DI_DMA_MASK 0x03FFFFE0

//commands , DICMDBUF0 bits 31:24
#define DI_CMD_INQUIRY 0x12
#define DI_CMD_READ 0xA8//sub 0x40 (bits 7:0) = disc id
#define DI_CMD_SEEK 0xAB
#define DI_CMD_REQ_ERROR 0xE0
#define DI_CMD_AUDIO_STREAM 0xE1
#define DI_CMD_AUDIO_STATUS 0xE2
#define DI_CMD_STOP_MOTOR 0xE3
#define DI_CMD_AUDIO_CFG 0xE4

enum di_op
{
	DI_OP_NONE,
	DI_OP_INQUIRY,
	DI_OP_READ,
	DI_OP_READ_ID,
	DI_OP_SEEK,
	DI_OP_REQ_ERROR,
	DI_OP_AUDIO_STREAM,
	DI_OP_AUDIO_STATUS,
	DI_OP_STOP_MOTOR,
	DI_OP_AUDIO_CFG,
	DI_OP_BAD,
};
//DICMDBUF0 -> DI_OP_*
u32 di_decode(u32 cmd0);

//drive errors (request error : status byte 31:24 , sense 23:0 , scsi style key/asc/ascq)
#define DI_STAT_READY 0x00
#define DI_STAT_COVER_OPEN 0x01
#define DI_STAT_MOTOR_STOPPED 0x04
#define DI_ERR_NONE 0x000000
#define DI_ERR_NO_MEDIA 0x023A00//not ready , medium not present
#define DI_ERR_BAD_CMD 0x052000//illegal request , invalid command
#define DI_ERR_LBA 0x052100//illegal request , address out of range
#define DI_ERR_AUDIO 0x052401//invalid audio command

//disc : the nominal gcm size , reads past it fail , reads past the image file (trimmed images) give 0s
#define DI_DISC_SIZE 0x57058000ull

//timing (gekko cycles) : command overhead , a seek away from the last read , transfer rate
#define DI_CYC_US 486//gekko cycles per us
#define DI_CYC_CMD (50 * DI_CYC_US)
#define DI_CYC_SEEK (1000 * DI_CYC_US)//+ up to DI_CYC_SEEK_FULL over the whole disc
#define DI_CYC_SEEK_FULL (100000 * DI_CYC_US)
#define DI_CYC_SPINUP (300000 * DI_CYC_US)//read/seek w/ the motor stopped
#define DI_CYC_BYTE 162//3 MB/s
//cycles from the start of op (ofs/len for reads) to its completion , moves the head model
u64 di_op_cycles(u32 op, u64 ofs, u32 len);

//inquiry reply (0x20 bytes) : revision 0x0002 , device code 0 , date 0x20010608 , nullGC's choice
#define DI_INQ_REV 0x0002
#define DI_INQ_DEV 0x0000
#define DI_INQ_DATE 0x20010608

//off relative to 0xCC006000 , sz 1/2/4 (see gc/mmio.h)
u32 di_read(u32 off, u32 sz);
void di_write(u32 off, u32 v, u32 sz);

//disc , the drive keeps it across resets , emulation thread (or before gc_start) only
//insert : false if the file can't be opened , insert/eject flip the cover and raise DI_CVR_INT
bool di_insert(const char* path);
void di_eject();
bool di_disc_present();
//raw image read for the hle boot (no timing) , 0s past the end of the file , false past DI_DISC_SIZE
bool di_disc_read(u64 ofs, void* dst, u32 len);

//gc_init (opens gc_cfg.disc_file , false if it can't) / gc_reset / gc_term
bool di_init();
void di_reset();
void di_term();
