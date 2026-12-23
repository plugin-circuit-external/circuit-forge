// The WCLAP thread-attach shim (ABI 1), from the Plugin Circuit bridge spike (spike/audio-instance).
// It lets the host run the audio thread on its own wasm instance: prepare reserves a pthread (stack, TLS, tid) without
// starting it, attach (attach.s) enters it on the host's audio instance, join cleans up after the host detaches.
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>

static void *attachedThreadMain(void *arg) { return arg; } // runs only when the host detaches

__attribute__((export_name("wclap_thread_abi_version"))) int32_t wclap_thread_abi_version(void) { return 1; }

__attribute__((export_name("wclap_thread_prepare"))) pthread_t wclap_thread_prepare(size_t stackSize) {
	pthread_attr_t attr;
	pthread_attr_init(&attr);
	if (stackSize) pthread_attr_setstacksize(&attr, stackSize);
	pthread_t thread;
	int r = pthread_create(&thread, &attr, attachedThreadMain, NULL);
	pthread_attr_destroy(&attr);
	return r ? 0 : thread;
}

__attribute__((export_name("wclap_thread_join"))) int32_t wclap_thread_join(pthread_t thread) {
	return pthread_join(thread, NULL);
}
