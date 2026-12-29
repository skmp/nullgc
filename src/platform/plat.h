#pragma once
#include "../basic_types.h"
#include <stddef.h>
#include <atomic>

//thin platform layer, plat_posix.cpp / plat_psl1ght.cpp
//no std::thread/std::mutex, psl1ght has no gthreads

//threads
typedef u32 plat_thread_fn(void* param);
struct plat_thread;

plat_thread* plat_thread_create(plat_thread_fn* fn, void* param);
//waits for the thread , frees it , returns what fn returned
u32 plat_thread_join(plat_thread* t);
//gives the core to another runnable thread , if any
void plat_thread_yield();
//the calling thread runs as soon as it wakes , before the normal ones (short work only) . false : not allowed
bool plat_thread_urgent();
//the calling thread mostly runs in what the others leave over (nice 10) , for good
void plat_thread_background();

//mutex
struct plat_mutex;

plat_mutex* plat_mutex_create();
void plat_mutex_destroy(plat_mutex* m);
void plat_mutex_lock(plat_mutex* m);
void plat_mutex_unlock(plat_mutex* m);

//condition variable
struct plat_cond;

plat_cond* plat_cond_create();
void plat_cond_destroy(plat_cond* c);
void plat_cond_wait(plat_cond* c, plat_mutex* m);
//false on timeout
bool plat_cond_wait_ms(plat_cond* c, plat_mutex* m, u32 ms);
void plat_cond_signal(plat_cond* c);
void plat_cond_broadcast(plat_cond* c);

//spin wait hint : x86 pause , arm yield , ppc low priority nop , a compiler barrier elsewhere
static inline void plat_cpu_relax()
{
#if defined(__i386__) || defined(__x86_64__)
	__builtin_ia32_pause();
#elif defined(__aarch64__) || (defined(__arm__) && (defined(__ARM_ARCH_6K__) || (defined(__ARM_ARCH) && __ARM_ARCH >= 7)))
	__asm__ __volatile__("yield" ::: "memory");
#elif defined(__powerpc__) || defined(__powerpc64__) || defined(__ppc__)
	__asm__ __volatile__("or 1,1,1\n\tor 2,2,2" ::: "memory");
#else
	__asm__ __volatile__("" ::: "memory");
#endif
}
//host cpus this process can run on (affinity mask , cgroup quota) , 1 if unknown
u32 plat_cpu_count();

//time
void plat_sleep_ms(u32 ms);
void plat_sleep_us(u32 us);
//monotonic
u64 plat_time_us();
//wall clock , seconds since 1970-01-01 utc
s64 plat_time_unix();
//local time offset from utc in seconds (for an rtc that keeps local time)
s32 plat_time_utc_ofs();

//files , random access , 64 bit offsets (disc images , sram , memcards , dumps)
struct plat_file;
enum plat_file_mode
{
	PLAT_FILE_READ,//existing , read only
	PLAT_FILE_RW,//existing , read/write
	PLAT_FILE_CREATE//created or truncated , read/write
};
plat_file* plat_file_open(const char* path, plat_file_mode mode);
void plat_file_close(plat_file* f);
u64 plat_file_size(plat_file* f);
//bytes transferred , short at eof/error
u32 plat_file_read(plat_file* f, u64 ofs, void* dst, u32 len);
u32 plat_file_write(plat_file* f, u64 ofs, const void* src, u32 len);
//on the disk , false : it didn't get there (full , pulled)
bool plat_file_sync(plat_file* f);
//anything has that name
bool plat_file_exists(const char* path);
bool plat_file_rename(const char* from, const char* to);
bool plat_file_delete(const char* path);
//w/ the ones above it , true if it's there after
bool plat_dir_make(const char* path);

//host pages
size_t plat_page_size();
//page aligned , zeroed , read/write
void* plat_page_alloc(size_t size);
void plat_page_free(void* ptr, size_t size);
bool plat_page_protect(void* ptr, size_t size, bool writable);

//address space , reserve is PROT_NONE , commit makes it read/write and zeroed
//hosts w/o it return 0 from reserve (no fastmem window , see gmem.cpp)
enum plat_prot
{
	PLAT_PROT_NONE,
	PLAT_PROT_RO,
	PLAT_PROT_RW
};
void* plat_vmem_reserve(size_t size);
bool plat_vmem_commit(void* ptr, size_t size);
bool plat_vmem_protect(void* ptr, size_t size, plat_prot prot);
void plat_vmem_release(void* ptr, size_t size);
