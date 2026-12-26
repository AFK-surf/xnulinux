// SPDX-License-Identifier: GPL-2.0-only
/*
 * Verify objc_msgSend() without FEAT_LSE2 does not jump to 0 during concurrent cache fills (xnu-patches/0031,
 * linux64_objc_cache_hit()). Build/run in hosted macOS:
 *
 *   clang -O1 objc-cache-race.m -o objc-cache-race -framework Foundation && ./objc-cache-race
 *
 * 4 threads send new selectors to a new class for 20 s; exits 1 on null-IMP jump (158/2.6M on 4× Cortex-A78 unpatched).
 */
#include <objc/runtime.h>
#include <objc/message.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
enum { THREADS = 4, SELS = 200 };
static SEL sels[SELS]; static id obj; static _Atomic long turn, ready, sent, jumps; static _Atomic int stop;
static __thread sigjmp_buf jb;
static long imp(id self, SEL cmd) { return 1; }
static void bad(int s, siginfo_t *si, void *uc) { if (si->si_addr == 0) { jumps++; siglongjmp(jb, 1); } signal(s, SIG_DFL); }
static void *run(void *x) {
	long id_ = (long)x, seen = 0;
	while (!stop) {
		while (turn == seen && !stop); if (stop) break; seen = turn;
		for (volatile int i = 0; i < SELS; i++) { if (!sigsetjmp(jb, 0)) ((long (*)(id, SEL))objc_msgSend)(obj, sels[i]); }
		sent += SELS; ready++;
	}
	return 0;
}
int main(void) {
	struct sigaction sa = { .sa_flags = SA_SIGINFO | SA_NODEFER }; sa.sa_sigaction = bad; sigaction(SIGSEGV, &sa, 0); sigaction(SIGBUS, &sa, 0);
	char n[64]; for (int i = 0; i < SELS; i++) { snprintf(n, sizeof n, "race%d", i); sels[i] = sel_registerName(n); }
	pthread_t t[THREADS]; for (long i = 0; i < THREADS; i++) pthread_create(&t[i], 0, run, (void *)i);
	time_t end = time(0) + 20; long classes = 0;
	while (time(0) < end) {
		snprintf(n, sizeof n, "Race%ld", classes++); Class c = objc_allocateClassPair(objc_getClass("NSObject"), n, 0);
		for (int i = 0; i < SELS; i++) class_addMethod(c, sels[i], (IMP)imp, "q@:");
		objc_registerClassPair(c); obj = class_createInstance(c, 0); ready = 0; turn++; while (ready < THREADS);
	}
	stop = 1; for (int i = 0; i < THREADS; i++) pthread_join(t[i], 0);
	printf("%ld classes, %ld messages, %ld jumps to 0\n", classes, (long)sent, (long)jumps);
	return jumps != 0;
}
