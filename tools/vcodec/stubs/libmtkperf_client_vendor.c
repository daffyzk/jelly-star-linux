// SPDX-License-Identifier: MIT
/*
 * stand-in for mediatek's libmtkperf_client_vendor.so inside the vpud android root.
 * the real one asks the android mtkpower hal (over hwbinder) for cpu boost locks. there is no
 * hwbinder on our phone, so the real call blocks until the kernel's 5 s vpud ack timeout kills
 * the daemon. these return at once; cpufreq on linux does the scaling.
 */
int perf_lock_acq(int handle, int duration, int list[], int num) { (void)duration; (void)list; (void)num; return handle > 0 ? handle : 1; }
int perf_lock_rel(int handle) { (void)handle; return 0; }
int perf_lock_rel_async(int handle) { (void)handle; return 0; }
int perf_cus_lock_hint(int hint, int duration) { (void)hint; (void)duration; return 0; }
