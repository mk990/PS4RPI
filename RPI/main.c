#include "installer.h"
#include "net.h"
#include "http.h"
#include "server.h"
#include "util.h"
#include "KPutil.h"
#include "tv.h"

#include <orbis/libkernel.h>
#include <orbis/Sysmodule.h>
#include <orbis/SystemService.h>
#include <orbis/ShellUIUtil.h>
#include <orbis/UserService.h>

#define SERVER_PORT (12800)

int sceUserMainThreadPriority = 700;

size_t sceUserMainThreadStackSize = 512 * 1024;
size_t sceLibcHeapSize = 256 * 1024 * 1024;

static bool s_modules_loaded = false;
static bool s_user_service_initialized = false;

static bool load_modules(void);
static void unload_modules(void);

static void cleanup(void);

typedef struct {
	uid_t uid;
	uid_t ruid;
	uid_t svuid;
	gid_t rgid;
	gid_t svgid;
	uintptr_t prison;
	uintptr_t cdir;
	uintptr_t rdir;
	uintptr_t jdir;
	uint64_t sceProcType;
	uint64_t sonyCred;
	uint64_t sceProcCap;
} jbc_cred;

jbc_cred jailbreak_cred;
jbc_cred og;

int(*jbc_get_cred)(jbc_cred *ans);
int(*jbc_jailbreak_cred)(jbc_cred *ans);
int(*jbc_set_cred)(const jbc_cred *ans);


static bool s_jailbroken = false;

static bool jailbreak(void)
{
	int32_t handle = sceKernelLoadStartModule("/app0/sce_module/libjbc.prx", 0, NULL, 0, NULL, NULL);
	int ret;

	KernelPrintOut("libjbc handle is 0x%lx\n", handle);

	if (handle <= 0) {
		KernelPrintOut("Failed to load libjbc\n");
		return false;
	}

	ret = sceKernelDlsym(handle, "jbc_get_cred", (void**)&jbc_get_cred);
	KernelPrintOut("sceKernelDlsym(jbc_get_cred) returned 0x%lx\n", ret);

	ret = sceKernelDlsym(handle, "jbc_jailbreak_cred", (void**)&jbc_jailbreak_cred);
	KernelPrintOut("sceKernelDlsym(jbc_jailbreak_cred) returned 0x%lx\n", ret);

	ret = sceKernelDlsym(handle, "jbc_set_cred", (void**)&jbc_set_cred);
	KernelPrintOut("sceKernelDlsym(jbc_set_cred) returned 0x%lx\n", ret);

	if (!jbc_get_cred || !jbc_jailbreak_cred || !jbc_set_cred) {
		KernelPrintOut("libjbc is missing the expected exports\n");
		return false;
	}

	if (jbc_get_cred(&og) != 0 ||
	    jbc_jailbreak_cred(&jailbreak_cred) != 0 ||
	    jbc_set_cred(&jailbreak_cred) != 0) {
		EPRINTF("Unable to obtain jailbreak credentials.\n");
		return false;
	}

	s_jailbroken = true;
	return true;
}

/* Hand the original credentials back rather than leaving the process unjailed
   for whatever runs after us. */
static void unjailbreak(void)
{
	if (s_jailbroken && jbc_set_cred) {
		jbc_set_cred(&og);
		s_jailbroken = false;
	}
}

int main(int argc, const char* const argv[])
{
	const char* failure = "Unable to initialize RPI.";
	char ip_address[16];
	bool start_failure_notified = false;

	atexit(&cleanup);

	if (!jailbreak()) {
		failure = "Unable to obtain jailbreak credentials.";
		goto err;
	}
	if (!load_modules()) {
		failure = "Unable to load system modules.";
		goto err;
	}
	if (sceUserServiceInitialize(NULL) != 0) {
		failure = "User service initialization failed.";
		goto err;
	}
	s_user_service_initialized = true;
	if (!tv_start()) Notify("RPI\nTV display unavailable; the installer will keep running.");

	if (!net_init()) {
		failure = "Network service initialization failed.";
		goto err;
	}
	/* Wait before initializing download services: offline/DHCP is normal. */
	net_wait_ipv4(ip_address, sizeof(ip_address));
	tv_network(ip_address, SERVER_PORT);

	if (!app_inst_util_init()) {
		failure = "AppInstUtil initialization failed.";
		goto err;
	}
	if (!bgft_init()) {
		failure = "BGFT initialization failed.";
		goto err;
	}
	if (!http_init()) {
		failure = "HTTP/SSL initialization failed.";
		goto err;
	}

	for (;;) {
		if (!server_start(ip_address, SERVER_PORT, "/data")) {
			if (!start_failure_notified) {
				Notify("RPI\nCannot start port %d. Retrying every 5 seconds.", SERVER_PORT);
				start_failure_notified = true;
			}
		} else {
			start_failure_notified = false;
			Notify("RPI\nIP:     %s\nPort: %i", ip_address, SERVER_PORT);
			server_listen();
			server_stop();
		}
		sceKernelUsleep(5 * 1000 * 1000);
		net_wait_ipv4(ip_address, sizeof(ip_address));
		tv_network(ip_address, SERVER_PORT);
	}

err:
	EPRINTF("%s\n", failure);
	Notify("RPI\n%s", failure);
	/* Run teardown while all modules are still loaded, then return to shell. */
	cleanup();
	sceSystemServiceLoadExec((char*)"exit", NULL);
	return EXIT_FAILURE;
}

static bool load_modules(void) {
	int ret;

	if (s_modules_loaded) {
		goto done;
	}

	ret = sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_SYSCORE);
	if (ret) {
		EPRINTF("sceSysmoduleLoadModuleInternal(%s) failed: 0x%08X\n", STRINGIFY_DEEP(ORBIS_SYSMODULE_INTERNAL_SYS_CORE), ret);
		goto err;
	}

	ret = sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_SYSTEM_SERVICE);
	if (ret) {
		EPRINTF("sceSysmoduleLoadModuleInternal(%s) failed: 0x%08X\n", STRINGIFY_DEEP(ORBIS_SYSMODULE_INTERNAL_SYSTEM_SERVICE), ret);
		goto err_unload_sys_core;
	}

	ret = sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_USER_SERVICE);
	if (ret) {
		EPRINTF("sceSysmoduleLoadModuleInternal(%s) failed: 0x%08X\n", STRINGIFY_DEEP(ORBIS_SYSMODULE_INTERNAL_USER_SERVICE), ret);
		goto err_unload_system_service;
	}

	ret = sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_NETCTL);
	if (ret) {
		EPRINTF("sceSysmoduleLoadModuleInternal(%s) failed: 0x%08X\n", STRINGIFY_DEEP(ORBIS_SYSMODULE_INTERNAL_NETCTL), ret);
		goto err_unload_user_service;
	}

	ret = sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_NET);
	if (ret) {
		EPRINTF("sceSysmoduleLoadModuleInternal(%s) failed: 0x%08X\n", STRINGIFY_DEEP(ORBIS_SYSMODULE_INTERNAL_NET), ret);
		goto err_unload_netctl;
	}

	ret = sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_HTTP);
	if (ret) {
		EPRINTF("sceSysmoduleLoadModuleInternal(%s) failed: 0x%08X\n", STRINGIFY_DEEP(ORBIS_SYSMODULE_INTERNAL_HTTP), ret);
		goto err_unload_net;
	}

	ret = sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_SSL);
	if (ret) {
		EPRINTF("sceSysmoduleLoadModuleInternal(%s) failed: 0x%08X\n", STRINGIFY_DEEP(ORBIS_SYSMODULE_INTERNAL_SSL), ret);
		goto err_unload_http;
	}

	ret = sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_APP_INST_UTIL);
	if (ret) {
		EPRINTF("sceSysmoduleLoadModuleInternal(%s) failed: 0x%08X\n", STRINGIFY_DEEP(ORBIS_SYSMODULE_INTERNAL_APPINSTUTIL), ret);
		goto err_unload_ssl;
	}

	ret = sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_BGFT);
	if (ret) {
		EPRINTF("sceSysmoduleLoadModuleInternal(%s) failed: 0x%08X\n", STRINGIFY_DEEP(ORBIS_SYSMODULE_INTERNAL_BGFT), ret);
		goto err_unload_appinstutil;
	}

	ret = sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_NP_COMMON);
	if (ret) {
		EPRINTF("sceSysmoduleLoadModuleInternal(%s) failed: 0x%08X\n", STRINGIFY_DEEP(ORBIS_SYSMODULE_INTERNAL_NP_COMMON), ret);
		goto err_unload_bgft;
	}

	s_modules_loaded = true;

done:
	return true;

err_unload_bgft:
	ret = sceSysmoduleUnloadModuleInternal(ORBIS_SYSMODULE_INTERNAL_BGFT);
	if (ret) {
		EPRINTF("sceSysmoduleUnloadModuleInternal(%s) failed: 0x%08X\n", STRINGIFY_DEEP(ORBIS_SYSMODULE_INTERNAL_BGFT), ret);
	}

err_unload_appinstutil:
	ret = sceSysmoduleUnloadModuleInternal(ORBIS_SYSMODULE_INTERNAL_APP_INST_UTIL);
	if (ret) {
		EPRINTF("sceSysmoduleUnloadModuleInternal(%s) failed: 0x%08X\n", STRINGIFY_DEEP(ORBIS_SYSMODULE_INTERNAL_APPINSTUTIL), ret);
	}

err_unload_ssl:
	ret = sceSysmoduleUnloadModuleInternal(ORBIS_SYSMODULE_INTERNAL_SSL);
	if (ret) {
		EPRINTF("sceSysmoduleUnloadModuleInternal(%s) failed: 0x%08X\n", STRINGIFY_DEEP(ORBIS_SYSMODULE_INTERNAL_SSL), ret);
	}

err_unload_http:
	ret = sceSysmoduleUnloadModuleInternal(ORBIS_SYSMODULE_INTERNAL_HTTP);
	if (ret) {
		EPRINTF("sceSysmoduleUnloadModuleInternal(%s) failed: 0x%08X\n", STRINGIFY_DEEP(ORBIS_SYSMODULE_INTERNAL_HTTP), ret);
	}

err_unload_net:
	ret = sceSysmoduleUnloadModuleInternal(ORBIS_SYSMODULE_INTERNAL_NET);
	if (ret) {
		EPRINTF("sceSysmoduleUnloadModuleInternal(%s) failed: 0x%08X\n", STRINGIFY_DEEP(ORBIS_SYSMODULE_INTERNAL_NET), ret);
	}

err_unload_netctl:
	ret = sceSysmoduleUnloadModuleInternal(ORBIS_SYSMODULE_INTERNAL_NETCTL);
	if (ret) {
		EPRINTF("sceSysmoduleUnloadModuleInternal(%s) failed: 0x%08X\n", STRINGIFY_DEEP(ORBIS_SYSMODULE_INTERNAL_NETCTL), ret);
	}

err_unload_user_service:
	ret = sceSysmoduleUnloadModuleInternal(ORBIS_SYSMODULE_INTERNAL_USER_SERVICE);
	if (ret) {
		EPRINTF("sceSysmoduleUnloadModuleInternal(%s) failed: 0x%08X\n", STRINGIFY_DEEP(ORBIS_SYSMODULE_INTERNAL_USER_SERVICE), ret);
	}

err_unload_system_service:
	ret = sceSysmoduleUnloadModuleInternal(ORBIS_SYSMODULE_INTERNAL_SYSTEM_SERVICE);
	if (ret) {
		EPRINTF("sceSysmoduleUnloadModuleInternal(%s) failed: 0x%08X\n", STRINGIFY_DEEP(ORBIS_SYSMODULE_INTERNAL_SYSTEM_SERVICE), ret);
	}

err_unload_sys_core:
	ret = sceSysmoduleUnloadModuleInternal(ORBIS_SYSMODULE_INTERNAL_SYSCORE);
	if (ret) {
		EPRINTF("sceSysmoduleUnloadModuleInternal(%s) failed: 0x%08X\n", STRINGIFY_DEEP(ORBIS_SYSMODULE_INTERNAL_SYS_CORE), ret);
	}

err:
	return false;
}

static void unload_modules(void) {
	int ret;

	if (!s_modules_loaded) {
		return;
	}

	ret = sceSysmoduleUnloadModuleInternal(ORBIS_SYSMODULE_INTERNAL_NP_COMMON);
	if (ret) {
		EPRINTF("sceSysmoduleUnloadModuleInternal(%s) failed: 0x%08X\n", STRINGIFY_DEEP(ORBIS_SYSMODULE_INTERNAL_NP_COMMON), ret);
	}

	ret = sceSysmoduleUnloadModuleInternal(ORBIS_SYSMODULE_INTERNAL_BGFT);
	if (ret) {
		EPRINTF("sceSysmoduleUnloadModuleInternal(%s) failed: 0x%08X\n", STRINGIFY_DEEP(ORBIS_SYSMODULE_INTERNAL_BGFT), ret);
	}

	ret = sceSysmoduleUnloadModuleInternal(ORBIS_SYSMODULE_INTERNAL_APP_INST_UTIL);
	if (ret) {
		EPRINTF("sceSysmoduleUnloadModuleInternal(%s) failed: 0x%08X\n", STRINGIFY_DEEP(ORBIS_SYSMODULE_INTERNAL_APPINSTUTIL), ret);
	}

	ret = sceSysmoduleUnloadModuleInternal(ORBIS_SYSMODULE_INTERNAL_SSL);
	if (ret) {
		EPRINTF("sceSysmoduleUnloadModuleInternal(%s) failed: 0x%08X\n", STRINGIFY_DEEP(ORBIS_SYSMODULE_INTERNAL_SSL), ret);
	}

	ret = sceSysmoduleUnloadModuleInternal(ORBIS_SYSMODULE_INTERNAL_HTTP);
	if (ret) {
		EPRINTF("sceSysmoduleUnloadModuleInternal(%s) failed: 0x%08X\n", STRINGIFY_DEEP(ORBIS_SYSMODULE_INTERNAL_HTTP), ret);
	}

	ret = sceSysmoduleUnloadModuleInternal(ORBIS_SYSMODULE_INTERNAL_NET);
	if (ret) {
		EPRINTF("sceSysmoduleUnloadModuleInternal(%s) failed: 0x%08X\n", STRINGIFY_DEEP(ORBIS_SYSMODULE_INTERNAL_NET), ret);
	}

	ret = sceSysmoduleUnloadModuleInternal(ORBIS_SYSMODULE_INTERNAL_NETCTL);
	if (ret) {
		EPRINTF("sceSysmoduleUnloadModuleInternal(%s) failed: 0x%08X\n", STRINGIFY_DEEP(ORBIS_SYSMODULE_INTERNAL_NETCTL), ret);
	}

	ret = sceSysmoduleUnloadModuleInternal(ORBIS_SYSMODULE_INTERNAL_USER_SERVICE);
	if (ret) {
		EPRINTF("sceSysmoduleUnloadModuleInternal(%s) failed: 0x%08X\n", STRINGIFY_DEEP(ORBIS_SYSMODULE_INTERNAL_USER_SERVICE), ret);
	}

	ret = sceSysmoduleUnloadModuleInternal(ORBIS_SYSMODULE_INTERNAL_SYSTEM_SERVICE);
	if (ret) {
		EPRINTF("sceSysmoduleUnloadModuleInternal(%s) failed: 0x%08X\n", STRINGIFY_DEEP(ORBIS_SYSMODULE_INTERNAL_SYSTEM_SERVICE), ret);
	}

	ret = sceSysmoduleUnloadModuleInternal(ORBIS_SYSMODULE_INTERNAL_SYSCORE);
	if (ret) {
		EPRINTF("sceSysmoduleUnloadModuleInternal(%s) failed: 0x%08X\n", STRINGIFY_DEEP(ORBIS_SYSMODULE_INTERNAL_SYS_CORE), ret);
	}

	s_modules_loaded = false;
}

static void cleanup(void)
{
	server_stop();
	tv_stop();
	http_fini();
	bgft_fini();
	app_inst_util_fini();
	net_fini();
	if (s_user_service_initialized) {
		sceUserServiceTerminate();
		s_user_service_initialized = false;
	}
	unload_modules();
	unjailbreak();
}

void catchReturnFromMain(int exit_code) {}
