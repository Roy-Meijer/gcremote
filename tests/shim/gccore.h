/* Host-test shim: video, pad and thread calls used by main.c. */
#ifndef SHIM_GCCORE_H
#define SHIM_GCCORE_H
#define GCREMOTE_HOST 1
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <signal.h>
#include <pthread.h>
#include "gctypes.h"
#include "gcutil.h"

typedef struct { u32 viTVMode; u16 fbWidth; u16 efbHeight; u16 xfbHeight; } GXRModeObj;
#define VI_NON_INTERLACE  1
#define VI_DISPLAY_PIX_SZ 2
#define MEM_K0_TO_K1(x)   (x)
#define PAD_BUTTON_LEFT   0x0001
#define PAD_BUTTON_RIGHT  0x0002
#define PAD_BUTTON_DOWN   0x0004
#define PAD_BUTTON_UP     0x0008
#define PAD_TRIGGER_Z     0x0010
#define PAD_TRIGGER_R     0x0020
#define PAD_TRIGGER_L     0x0040
#define PAD_BUTTON_A      0x0100
#define PAD_BUTTON_B      0x0200
#define PAD_BUTTON_X      0x0400
#define PAD_BUTTON_Y      0x0800
#define PAD_BUTTON_START  0x1000

static volatile sig_atomic_t shim_quit;
static void shim_on_term(int sig) { (void)sig; shim_quit = 1; }

static inline void VIDEO_Init(void) { signal(SIGTERM, shim_on_term); signal(SIGINT, shim_on_term); signal(SIGPIPE, SIG_IGN); setvbuf(stdout, NULL, _IOLBF, 0); }
static inline GXRModeObj *VIDEO_GetPreferredMode(void *p) { static GXRModeObj m = {0, 640, 480, 480}; (void)p; return &m; }
static inline void *SYS_AllocateFramebuffer(GXRModeObj *m) { (void)m; static char fb[16]; return fb; }
static inline void console_init(void *fb, int x, int y, int w, int h, int stride) { (void)fb; (void)x; (void)y; (void)w; (void)h; (void)stride; }
static inline void VIDEO_Configure(GXRModeObj *m) { (void)m; }
static inline void VIDEO_SetNextFramebuffer(void *fb) { (void)fb; }
static inline void VIDEO_SetBlack(int b) { (void)b; }
static inline void VIDEO_Flush(void) {}
static inline void VIDEO_WaitVSync(void) { usleep(16667); }
static inline void PAD_Init(void) {}
static inline u32 PAD_ScanPads(void) { return 0; }
static inline u16 PAD_ButtonsHeld(int chan) { (void)chan; return getenv("GCREMOTE_TEST_HOLD_START") ? PAD_BUTTON_START : 0; }
static inline u16 PAD_ButtonsDown(int chan) { (void)chan; return shim_quit ? PAD_BUTTON_START : 0; }

/* time */
#include <time.h>
static inline u64 gettime(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (u64)t.tv_sec * 1000000000ull + t.tv_nsec; }
static inline u32 diff_msec(u64 start, u64 end) { return (u32)((end - start) / 1000000ull); }

/* mutexes */
typedef pthread_mutex_t *mutex_t;
static inline s32 LWP_MutexInit(mutex_t *m, bool recursive)
{
	pthread_mutexattr_t a;
	pthread_mutexattr_init(&a);
	if (recursive) pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
	*m = malloc(sizeof(pthread_mutex_t));
	return pthread_mutex_init(*m, &a);
}
static inline s32 LWP_MutexLock(mutex_t m) { return pthread_mutex_lock(m); }
static inline s32 LWP_MutexUnlock(mutex_t m) { return pthread_mutex_unlock(m); }
static inline s32 LWP_MutexTryLock(mutex_t m) { return pthread_mutex_trylock(m); }

/* counting semaphores (named sem_t in libogc; POSIX <semaphore.h> is not included here) */
typedef struct shim_sem { pthread_mutex_t m; pthread_cond_t c; u32 count, max; } *sem_t;
static inline s32 LWP_SemInit(sem_t *s, u32 start, u32 max)
{
	*s = malloc(sizeof(**s));
	pthread_mutex_init(&(*s)->m, NULL);
	pthread_cond_init(&(*s)->c, NULL);
	(*s)->count = start;
	(*s)->max = max;
	return 0;
}
static inline s32 LWP_SemWait(sem_t s)
{
	pthread_mutex_lock(&s->m);
	while (!s->count) pthread_cond_wait(&s->c, &s->m);
	s->count--;
	pthread_mutex_unlock(&s->m);
	return 0;
}
static inline s32 LWP_SemPost(sem_t s)
{
	pthread_mutex_lock(&s->m);
	if (s->count < s->max) s->count++;
	pthread_cond_signal(&s->c);
	pthread_mutex_unlock(&s->m);
	return 0;
}
static inline s32 LWP_SemTimedWait(sem_t s, const struct timespec *rel)
{
	struct timespec abs;
	clock_gettime(CLOCK_REALTIME, &abs);
	abs.tv_sec += rel->tv_sec;
	pthread_mutex_lock(&s->m);
	int r = 0;
	while (!s->count && r == 0) r = pthread_cond_timedwait(&s->c, &s->m, &abs);
	if (s->count) { s->count--; r = 0; }
	pthread_mutex_unlock(&s->m);
	return r ? -1 : 0;
}
static inline s32 LWP_SemDestroy(sem_t s)
{
	pthread_cond_destroy(&s->c);
	pthread_mutex_destroy(&s->m);
	free(s);
	return 0;
}

/* system */
#define SYS_HOTRESET 1
static inline u32 SYS_GetArena1Size(void) { return 0; }
static inline void SYS_ResetSystem(s32 reset, u32 code, s32 force) { (void)reset; (void)code; (void)force; puts("FAKE CONSOLE RESET"); fflush(stdout); exit(55); }

typedef pthread_t lwp_t;
static inline lwp_t LWP_GetSelf(void) { return pthread_self(); }
static inline s32 LWP_JoinThread(lwp_t t, void **ret) { return pthread_join(t, ret); }
static inline s32 LWP_CreateThread(lwp_t *t, void *(*fn)(void *), void *arg, void *stack, u32 size, u8 prio)
{
	(void)stack; (void)prio;
	pthread_attr_t a;
	pthread_attr_init(&a);
	pthread_attr_setstacksize(&a, size);      /* same stack size as on the console */
	return pthread_create(t, &a, fn, arg);
}
#endif
