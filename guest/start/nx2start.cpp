/* SPDX-License-Identifier: GPL-2.0-or-later
 * Starts what a picture needs, in the place of init: file systems, policy,
 * properties, the log, then the services of os/init/nx2phone-picture.rc.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 * For the graphics test builds (stage 3). The complete system gets its own
 * init in stage 4. A program for the phone system's C library, built by
 * tools/bionic/services.sh.
 *
 *   nx2start [-t <seconds>] [-s <service>]... [-p <name>=<value>]...
 *   nx2start -i [-t <seconds>] [-p <name>=<value>]...
 *     does the work of init's first stages, then starts the package's own init as
 *     process 1 of its own namespaces and takes the system's log out of them
 *     -s   only these services, in this order (default: all of them)
 *     -t   end after so many seconds (default: when surfaceflinger has ended)
 *
 * Everything the programs log comes out of stdout as "LOG <priority> <tag>:
 * <text>", everything of our own as "START <text>".
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sys/sysmacros.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include <property_info_serializer/property_info_serializer.h>

extern "C" {
int __system_property_area_init(void);
int __system_property_add(const char *name, unsigned namelen, const char *value, unsigned valuelen);
int __system_property_update(prop_info *pi, const char *value, unsigned len);
}

namespace {

void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void say(const char *fmt, ...)
{
	char b[600];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(b, sizeof(b), fmt, ap);
	va_end(ap);
	printf("START %s\n", b);
}

/* 0 is good; said either way, so nothing fails in silence */
int step(const char *what, int r)
{
	if (r)
		say("ERROR %s: %s", what, strerror(errno));
	else
		say("ok %s", what);
	return r;
}

std::string content(const char *path)
{
	std::string s;
	char b[65536];
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	ssize_t n = 0;
	while (fd >= 0 && (n = read(fd, b, sizeof(b))) > 0)
		s.append(b, static_cast<size_t>(n));
	if (n < 0)
		say("ERROR reading %s after %zu bytes: %s", path, s.size(), strerror(errno));
	if (fd >= 0)
		close(fd);
	return s;
}

int put(const char *path, const std::string &s, mode_t mode)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
	ssize_t n = fd < 0 ? -1 : write(fd, s.data(), s.size());   /* one write: selinuxfs wants the policy whole */
	int e = errno;
	if (fd >= 0)
		close(fd);
	errno = e;
	return n == static_cast<ssize_t>(s.size()) ? 0 : -1;
}

/* ---- services ---- */
struct service {
	const char *name, *path;
	pid_t pid = 0;
	int runs = 0;
	uint64_t since = 0;
};
std::mutex services_lock;
std::vector<service> services = {
	{ "servicemanager", "/system/bin/servicemanager" },
	{ "vendor.gralloc-allocator-nx2", "/vendor/bin/hw/vendor.nx2.graphics.allocator-service" },
	{ "vendor.hwcomposer-nx2", "/vendor/bin/hw/vendor.nx2.graphics.composer-service" },
	{ "surfaceflinger", "/system/bin/surfaceflinger" },
	{ "bootanim", "/system/bin/bootanimation" },
};

uint64_t now_ms()
{
	timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return static_cast<uint64_t>(t.tv_sec) * 1000 + static_cast<uint64_t>(t.tv_nsec) / 1000000;
}

pid_t spawn(const char *path, const std::vector<std::string> &args)
{
	std::vector<char *> argv{ const_cast<char *>(path) };
	for (const auto &a : args)
		argv.push_back(const_cast<char *>(a.c_str()));
	argv.push_back(nullptr);
	/* /init.environ.rc of the package */
	static const char *const envp[] = {
		"PATH=/product/bin:/apex/com.android.runtime/bin:/system_ext/bin:/system/bin:/odm/bin:/vendor/bin",
		"ANDROID_BOOTLOGO=1", "ANDROID_ROOT=/system", "ANDROID_ASSETS=/system/app", "ANDROID_DATA=/data", "ANDROID_STORAGE=/storage",
		"ANDROID_ART_ROOT=/apex/com.android.art", "ANDROID_I18N_ROOT=/apex/com.android.i18n",
		"ANDROID_TZDATA_ROOT=/apex/com.android.tzdata", "EXTERNAL_STORAGE=/sdcard", nullptr };
	pid_t p = vfork();
	if (!p) {
		execve(path, argv.data(), const_cast<char *const *>(envp));
		_exit(127);
	}
	return p;
}

void start(const std::string &name)
{
	std::lock_guard<std::mutex> g(services_lock);
	for (auto &s : services)
		if (name == s.name && !s.pid) {
			s.pid = spawn(s.path, {});
			s.runs++;
			s.since = now_ms();
			say("%s: %s, pid %d", s.pid < 0 ? "ERROR" : "started", s.name, s.pid);
			if (s.pid < 0)
				s.pid = 0;
			return;
		}
}

/* ---- properties, the part of init's property service that is needed ---- */
std::mutex props_lock;

int set_property(const std::string &name, const std::string &value, const char *who)
{
	if (name.rfind("ctl.", 0) == 0) {
		say("%s: %s = %s", who, name.c_str(), value.c_str());
		if (name == "ctl.start")
			start(value);
		return 0;
	}
	std::lock_guard<std::mutex> g(props_lock);
	auto *pi = const_cast<prop_info *>(__system_property_find(name.c_str()));
	int r;
	if (!pi)
		r = __system_property_add(name.c_str(), static_cast<unsigned>(name.size()), value.c_str(), static_cast<unsigned>(value.size()));
	else if (name.rfind("ro.", 0) == 0)
		return 0x0b;   /* PROP_ERROR_READ_ONLY_PROPERTY */
	else
		r = __system_property_update(pi, value.c_str(), static_cast<unsigned>(value.size()));
	if (r || strcmp(who, "build.prop"))
		say("%s: %s = %s%s", who, name.c_str(), value.c_str(), r ? " ERROR" : "");
	return r ? 0x14 : 0;           /* PROP_ERROR_SET_FAILED */
}

bool wait_property(const char *name, const char *value, int ms)
{
	char b[PROP_VALUE_MAX];
	for (int i = 0; i < ms / 10; i++) {
		if (__system_property_get(name, b) > 0 && !strcmp(b, value))
			return true;
		usleep(10000);
	}
	return false;
}

void load_props(const char *path)
{
	std::string all = content(path);
	int n = 0;
	for (size_t at = 0; at < all.size();) {
		size_t end = std::min(all.find('\n', at), all.size());
		std::string l = all.substr(at, end - at);
		at = end + 1;
		size_t eq = l.find('=');
		if (l.empty() || l[0] == '#' || eq == std::string::npos || l.rfind("import", 0) == 0)
			continue;
		n += !set_property(l.substr(0, eq), l.substr(eq + 1), "build.prop");
	}
	say("%d properties from %s", n, path);
}

bool read_all(int fd, void *p, size_t n)
{
	auto *c = static_cast<char *>(p);
	for (ssize_t r; n; c += r, n -= static_cast<size_t>(r))
		if ((r = recv(fd, c, n, 0)) <= 0)
			return false;
	return true;
}

void *property_thread(void *arg)
{
	int s = *static_cast<int *>(arg);
	for (int c; (c = accept4(s, nullptr, nullptr, SOCK_CLOEXEC)) >= 0; close(c)) {
		uint32_t cmd, len;
		ucred who{};
		socklen_t wl = sizeof(who);
		getsockopt(c, SOL_SOCKET, SO_PEERCRED, &who, &wl);
		char by[32];
		snprintf(by, sizeof(by), "pid %d", who.pid);
		if (!read_all(c, &cmd, sizeof(cmd)))
			continue;
		std::string part[2];
		if (cmd == 0x00020001) {       /* PROP_MSG_SETPROP2 */
			bool ok = true;
			for (auto &p : part) {
				ok = ok && read_all(c, &len, sizeof(len)) && len < 65536;
				if (ok) {
					p.resize(len);
					ok = !len || read_all(c, p.data(), len);
				}
			}
			uint32_t r = ok ? static_cast<uint32_t>(set_property(part[0], part[1], by)) : 0x08;
			send(c, &r, sizeof(r), MSG_NOSIGNAL);
		} else if (cmd == 1) {         /* PROP_MSG_SETPROP: fixed fields */
			char name[32], value[92];
			if (read_all(c, name, sizeof(name)) && read_all(c, value, sizeof(value)))
				set_property(std::string(name, strnlen(name, sizeof(name))), std::string(value, strnlen(value, sizeof(value))), by);
		} else {
			say("properties: unknown command %#x from %s", cmd, by);
		}
	}
	return nullptr;
}

int listen_at(const char *path, int type)
{
	int s = socket(AF_UNIX, type | SOCK_CLOEXEC, 0);
	sockaddr_un a{};
	a.sun_family = AF_UNIX;
	snprintf(a.sun_path, sizeof(a.sun_path), "%s", path);
	unlink(path);
	if (s < 0 || bind(s, reinterpret_cast<sockaddr *>(&a), sizeof(a)) || chmod(path, 0666) || (type == SOCK_STREAM && listen(s, 16)))
		return -1;
	return s;
}

int properties()
{
	std::vector<android::properties::PropertyInfoEntry> infos;
	std::string trie, error;
	for (const char *f : { "/system/etc/selinux/plat_property_contexts", "/system_ext/etc/selinux/system_ext_property_contexts",
			       "/vendor/etc/selinux/vendor_property_contexts", "/product/etc/selinux/product_property_contexts" }) {
		std::vector<std::string> errors;
		std::string text = content(f);
		if (!text.empty())
			android::properties::ParsePropertyInfoFile(text, false, &infos, &errors);
		for (const auto &e : errors)
			say("%s: %s", f, e.c_str());
	}
	/* Files of an earlier start would be written over while this process has them
	 * mapped since its first instruction: it then finds no directory at all. */
	if (DIR *d = opendir("/dev/__properties__")) {
		while (const dirent *e = readdir(d))
			if (e->d_name[0] != '.' && unlinkat(dirfd(d), e->d_name, 0))
				say("ERROR /dev/__properties__/%s: %s", e->d_name, strerror(errno));
		closedir(d);
	}
	mkdir("/dev/__properties__", 0711);
	if (!android::properties::BuildTrie(infos, "u:object_r:default_prop:s0", "string", &trie, &error)) {
		say("ERROR directory of the properties: %s", error.c_str());
		return -1;
	}
	if (step("/dev/__properties__/property_info", put("/dev/__properties__/property_info", trie, 0444)) ||
	    step("memory of the properties", __system_property_area_init()))
		return -1;
	static int s;
	if (step("property_service", (s = listen_at("/dev/socket/property_service", SOCK_STREAM)) < 0))
		return -1;
	set_property("ro.property_service.version", "2", "start");
	pthread_t t;
	return pthread_create(&t, nullptr, property_thread, &s);
}

/* ---- the log, as long as there is no logd ---- */
void *log_thread(void *arg)
{
	int s = *static_cast<int *>(arg);
	static char b[5120];
	for (ssize_t n; (n = recv(s, b, sizeof(b) - 1, 0)) > 0;) {
		b[n] = 0;
		if (n < 13 || (b[0] != 0 && b[0] != 3 && b[0] != 4))   /* main, system, crash; the others are binary */
			continue;
		const char *tag = b + 12, *text = tag + strlen(tag) + 1;
		if (text < b + n)
			printf("LOG %c %s: %s\n", "??VDIWEF"[b[11] & 7], tag, text);
	}
	return nullptr;
}

int prepare()
{
	int bad = 0;
	umask(0);
	mkdir("/dev/socket", 0755);
	static int log_sock = listen_at("/dev/socket/logdw", SOCK_DGRAM);
	pthread_t t;
	if (!step("logdw", log_sock < 0))
		pthread_create(&t, nullptr, log_thread, &log_sock);
	bad |= step("selinuxfs", mount("selinuxfs", "/sys/fs/selinux", "selinuxfs", 0, nullptr) && errno != EBUSY);
	bad |= step("policy", put("/sys/fs/selinux/load", content("/vendor/etc/selinux/precompiled_sepolicy"), 0));
	mkdir("/dev/binderfs", 0755);
	bad |= step("binderfs", mount("binder", "/dev/binderfs", "binder", 0, "stats=global"));
	for (const char *n : { "binder", "hwbinder", "vndbinder" }) {
		std::string to = std::string("/dev/binderfs/") + n, from = std::string("/dev/") + n;
		chmod(to.c_str(), 0666);
		symlink(to.c_str(), from.c_str());
	}
	bad |= properties();
	for (const char *f : { "/system/build.prop", "/vendor/build.prop", "/system_ext/etc/build.prop", "/product/etc/build.prop" })
		if (!access(f, R_OK))
			load_props(f);
	/* where SurfaceFlinger keeps finished shaders (init.rc, on post-fs-data); it waits 5 s for the word */
	mkdir("/data/misc", 01771);
	if (!step("/data/misc/surfaceflinger", mkdir("/data/misc/surfaceflinger", 0700) && errno != EEXIST))
		set_property("service.sf.cache_dir_available", "1", "start");
	/* the linker's name spaces, as init does it (GenerateLinkerConfiguration) */
	bad |= step("/linkerconfig", mount("tmpfs", "/linkerconfig", "tmpfs", 0, "mode=0755") && errno != EBUSY);
	int st = -1;
	pid_t p = spawn("/apex/com.android.runtime/bin/linkerconfig", { "--target", "/linkerconfig" });
	if (p > 0)
		waitpid(p, &st, 0);
	errno = 0;
	bad |= step("loader configuration", st || access("/linkerconfig/ld.config.txt", R_OK));
	return bad;
}

/* ---- instead of init's first stage and its SELinux setup ----
 * Both are made for a machine with a boot loader, partitions and dm-verity.
 * Here the host has mounted the disk; left to do are the mounts the second
 * stage expects (first_stage_init.cpp, FirstStageMain), the policy and the
 * modules, which lie unpacked on the disk: init mounts an empty /apex over
 * them, so they get a second place, and a script with one bind mount each
 * takes the place of apexd. All of it is in namespaces of its own and gone
 * when init ends. */
/* A folder of the disk that nothing else knows. Not below /mnt: vold unmounts
 * all it finds there when it starts. */
constexpr char log_fifo[] = "/nx2/log";

int become_init(const std::vector<std::string> &props)
{
	int bad = 0;
	umask(0);
	bad |= step("own mount points", unshare(CLONE_NEWNS) || mount(nullptr, "/", nullptr, MS_PRIVATE | MS_REC, nullptr));
	bad |= step("/dev", mount("tmpfs", "/dev", "tmpfs", MS_NOSUID, "mode=0755"));   /* ueventd makes the rest of the nodes */
	bad |= step("/mnt", mount("tmpfs", "/mnt", "tmpfs", MS_NOEXEC | MS_NOSUID | MS_NODEV, "mode=0755,uid=0,gid=1000"));
	for (const char *d : { "/dev/pts", "/dev/socket", "/dev/dm-user", "/mnt/vendor", "/mnt/product", "/nx2/apex" })
		bad |= step(d, mkdir(d, 0755) && errno != EEXIST);
	bad |= step("devpts", mount("devpts", "/dev/pts", "devpts", 0, nullptr));
	const struct { const char *path; mode_t mode; dev_t dev; } nodes[] = {
		{ "/dev/kmsg", 0600, makedev(1, 11) }, { "/dev/kmsg_debug", 0622, makedev(1, 11) }, { "/dev/random", 0666, makedev(1, 8) },
		{ "/dev/urandom", 0666, makedev(1, 9) }, { "/dev/ptmx", 0666, makedev(5, 2) }, { "/dev/null", 0666, makedev(1, 3) },
	};
	for (const auto &n : nodes)
		bad |= step(n.path, mknod(n.path, S_IFCHR | n.mode, n.dev));
	/* What programs write to. init makes the root read-only, which a mount of
	 * its own does not follow. */
	for (const char *d : { "/data", "/metadata" })
		bad |= step(d, mount(d, d, nullptr, MS_BIND, nullptr));
	/* init has to be process 1, and is it in a namespace of its own */
	bad |= step("/proc", mount("proc", "/proc", "proc", 0, "hidepid=2,gid=3009"));
	bad |= step("selinuxfs", mount("selinuxfs", "/sys/fs/selinux", "selinuxfs", 0, nullptr) && errno != EBUSY);
	bad |= step("policy", put("/sys/fs/selinux/load", content("/vendor/etc/selinux/precompiled_sepolicy"), 0));
	bad |= step("kernel log without a limit", put("/proc/sys/kernel/printk_devkmsg", "on\n", 0));   /* init logs there */

	bad |= step("Module", mount("/apex", "/nx2/apex", nullptr, MS_BIND | MS_REC, nullptr));
	std::string rc = "on early-init\n";
	int modules = 0;
	if (DIR *d = opendir("/nx2/apex")) {
		while (const dirent *e = readdir(d))
			if (e->d_name[0] != '.' && e->d_type == DT_DIR && !strchr(e->d_name, '@')) {
				std::string n = e->d_name;
				rc += "    mkdir /apex/" + n + " 0755\n    mount none /nx2/apex/" + n + " /apex/" + n + " bind rec\n";
				modules++;
			}
		closedir(d);
	}
	rc += "    copy /nx2/apex/apex-info-list.xml /apex/apex-info-list.xml\n    chmod 0644 /apex/apex-info-list.xml\n"
	      "    setprop apexd.status ready\n    perform_apex_config --bootstrap\n"
	      "    write /dev/kmsg \"<5>nx2phone: picture 1/6 modules mounted, loader set up\"\n";
	bad |= step("/nx2/module.rc", modules ? put("/nx2/module.rc", rc, 0444) : -1);

	/* init reads this file before all others (second_stage_resources.h) */
	std::string text;
	for (const auto &p : props)
		text += p + "\n";
	bad |= step("/second_stage_resources", mount("tmpfs", "/second_stage_resources", "tmpfs", MS_NOEXEC | MS_NOSUID | MS_NODEV, "mode=0755"));
	for (const char *d : { "/second_stage_resources/system", "/second_stage_resources/system/etc", "/second_stage_resources/system/etc/ramdisk" })
		mkdir(d, 0755);
	bad |= step("properties for init", put("/second_stage_resources/system/etc/ramdisk/build.prop", text, 0444));

	bad |= step("context of init", put("/proc/self/attr/exec", "u:r:init:s0", 0));
	char now[24];
	timespec t;
	clock_gettime(CLOCK_BOOTTIME, &t);
	snprintf(now, sizeof(now), "%lld", static_cast<long long>(t.tv_sec) * 1000000000LL + t.tv_nsec);
	setenv("FIRST_STAGE_STARTED_AT", now, 1);
	setenv("SELINUX_STARTED_AT", now, 1);
	say("%d modules, %s", modules, bad ? "not everything is ready, it goes on all the same" : "on with init");
	fflush(stdout);
	const char *const args[] = { "/system/bin/init", "second_stage", nullptr };
	execv(args[0], const_cast<char **>(args));
	say("ERROR %s: %s", args[0], strerror(errno));
	return 1;
}

/* logcat -v brief, "W/tag  ( 123): text" -> "LOG W tag: text" */
void log_line(char *l)
{
	char *open = l[0] && l[1] == '/' ? strchr(l, '(') : nullptr, *text = open ? strstr(open, "): ") : nullptr;
	if (!text) {
		if (l[0] && strncmp(l, "--------- ", 10))   /* "beginning of main" */
			printf("LOG I logcat: %s\n", l);
		return;
	}
	while (open > l + 2 && open[-1] == ' ')
		open--;
	*open = 0;
	printf("LOG %c %s: %s\n", l[0], l + 2, text + 3);
}

/* Stays outside with the numbers of the first namespace: takes what logcat
 * writes (service nx2-logcat of the script), ends init when asked to. */
int with_init(int seconds, const std::vector<std::string> &props, const volatile sig_atomic_t &enough)
{
	if (step("/nx2", mount("tmpfs", "/nx2", "tmpfs", MS_NOEXEC | MS_NOSUID | MS_NODEV, "mode=0755")))
		return 1;
	int log = mkfifo(log_fifo, 0600) ? -1 : open(log_fifo, O_RDWR | O_NONBLOCK | O_CLOEXEC);   /* never sees its end */
	step(log_fifo, log < 0);
	if (step("process numbers", unshare(CLONE_NEWPID)))
		return 1;
	fflush(stdout);
	pid_t init = fork();
	if (!init)
		_exit(become_init(props));
	if (step("init", init < 0))
		return 1;
	const uint64_t begin = now_ms();
	static char line[4096];
	size_t have = 0;
	int st = 0;
	bool asked = false;
	for (pid_t p = 0; p != init;) {
		pollfd f = { log, POLLIN, 0 };
		poll(&f, log >= 0, 50);
		for (ssize_t n; log >= 0 && (n = read(log, line + have, sizeof(line) - 1 - have)) > 0;) {
			have += static_cast<size_t>(n);
			line[have] = 0;
			char *at = line;
			for (char *nl; (nl = strchr(at, '\n')); at = nl + 1) {
				*nl = 0;
				log_line(at);
			}
			have -= static_cast<size_t>(at - line);
			memmove(line, at, have);
			if (have == sizeof(line) - 1) {   /* longer than any line of logcat */
				log_line(line);
				have = 0;
			}
		}
		if (!asked && (enough || (seconds && now_ms() - begin > static_cast<uint64_t>(seconds) * 1000))) {
			asked = true;
			std::string stats = content("/proc/loadavg");
			say("init is ended after %llu ms, load %s", static_cast<unsigned long long>(now_ms() - begin), stats.substr(0, stats.find('\n')).c_str());
			kill(init, SIGKILL);   /* and with it everything in its namespace */
		}
		p = waitpid(init, &st, WNOHANG);
		if (p < 0 && errno != EINTR)
			break;
	}
	say("init: %s %d after %llu ms", WIFSIGNALED(st) ? "signal" : "status", WIFSIGNALED(st) ? WTERMSIG(st) : WEXITSTATUS(st),
	    static_cast<unsigned long long>(now_ms() - begin));
	fflush(stdout);
	return asked ? 0 : WIFSIGNALED(st) ? 128 + WTERMSIG(st) : WEXITSTATUS(st) ? WEXITSTATUS(st) : 1;
}

}  // namespace

volatile sig_atomic_t asked_to_end;

int main(int argc, char **argv)
{
	signal(SIGTERM, [](int) { asked_to_end = 1; });
	int seconds = 0;
	bool init = false;
	std::vector<std::string> wanted, extra;
	setvbuf(stdout, nullptr, _IOLBF, 0);
	signal(SIGPIPE, SIG_IGN);
	for (int o; (o = getopt(argc, argv, "it:s:p:")) != -1;)
		if (o == 'i')
			init = true;
		else if (o == 't')
			seconds = atoi(optarg);
		else if (o == 's')
			wanted.emplace_back(optarg);
		else if (o == 'p')
			extra.emplace_back(optarg);
		else
			return 2;
	if (init)
		return with_init(seconds, extra, asked_to_end);
	if (prepare())
		say("not everything is ready, it goes on all the same");
	for (const auto &e : extra) {
		size_t eq = e.find('=');
		if (eq != std::string::npos)
			set_property(e.substr(0, eq), e.substr(eq + 1), "start");
	}
	if (wanted.empty())
		wanted = { "servicemanager", "vendor.gralloc-allocator-nx2", "vendor.hwcomposer-nx2", "surfaceflinger" };   /* it starts bootanim */
	for (const auto &w : wanted) {
		start(w);
		if (w == "servicemanager" && !wait_property("servicemanager.ready", "true", 10000))
			say("ERROR servicemanager is not ready after 10 s");
	}
	const uint64_t begin = now_ms();
	int died = 0;
	for (bool on = true; on;) {
		int st;
		for (pid_t p; (p = waitpid(-1, &st, WNOHANG)) > 0;) {
			std::lock_guard<std::mutex> g(services_lock);
			for (auto &s : services)
				if (s.pid == p) {
					say("%s: %s after %llu ms, %s %d", s.name, WIFSIGNALED(st) ? "crashed" : "ended",
					    static_cast<unsigned long long>(now_ms() - s.since), WIFSIGNALED(st) ? "Signal" : "Status",
					    WIFSIGNALED(st) ? WTERMSIG(st) : WEXITSTATUS(st));
					s.pid = 0;
					died++;
					on = on && strcmp(s.name, "surfaceflinger");
				}
		}
		if (asked_to_end || (seconds && now_ms() - begin > static_cast<uint64_t>(seconds) * 1000))
			on = false;
		usleep(50000);
	}
	std::lock_guard<std::mutex> g(services_lock);
	int alive = 0;
	for (auto &s : services)
		if (s.pid > 0) {
			say("runs: %s", s.name);
			alive++;
		}
	std::string log = content("/dev/binderfs/binder_logs/stats");
	say("binder: %s", log.substr(0, 300).c_str());
	for (auto &s : services)
		if (s.pid > 0)
			kill(s.pid, SIGKILL);
	say("END %d run, %d ended", alive, died);
	fflush(stdout);
	_exit(died ? 1 : 0);
}
