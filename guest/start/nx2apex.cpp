/* SPDX-License-Identifier: GPL-2.0-or-later
 * The modules (APEX) for the phone system's own start script, in the place of
 * apexd: on our disk they lie unpacked, so each only needs a bind mount
 * instead of a loop device, a file system and dm-verity.
 * Project maintainer: EreCore (Dean Schroeder)
 *
 *   apexd --bootstrap     as apexd-bootstrap: for what starts before /data is there
 *   apexd                 the same in init's second mount namespace, then the
 *                         service "apexservice": it tells which modules there are
 *                         (keystore2 and the package manager ask) and refuses to
 *                         change any
 *   apexd --snapshotde    as apexd-snapshotde: nothing to restore, all is ready
 *
 * On the disk it is /system/bin/apexd: init lets only a program of this name
 * into a namespace whose modules are not there yet (service.cpp,
 * SetMountNamespace). nx2start -i has put the modules at /nx2/apex. apexd.status goes the way
 * the start script waits for (starting, activated, ready). Nothing is checked,
 * updated or rolled back here: the modules are part of the read-only disk. init
 * starts it again whenever somebody asks for the service while it is not there.
 * It uses the linker and the libc for the first programs (/system/bin/bootstrap,
 * /system/lib64/bootstrap), as those of all others are in one of the modules.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <unistd.h>
#include <vector>

#include <aidl/android/apex/BnApexService.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...)   /* to the kernel's log, as apexd does it */
{
	static int kmsg = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
	char b[400];
	int n = snprintf(b, sizeof(b), "<5>nx2apex: ");
	va_list ap;
	va_start(ap, fmt);
	n += vsnprintf(b + n, sizeof(b) - static_cast<size_t>(n) - 1, fmt, ap);
	va_end(ap);
	if (n > static_cast<int>(sizeof(b)) - 2)
		n = sizeof(b) - 2;
	b[n++] = '\n';
	if (kmsg < 0 || write(kmsg, b, static_cast<size_t>(n)) != n)
		fwrite(b, 1, static_cast<size_t>(n), stderr);
}

static int status(const char *s)
{
	int r = __system_property_set("apexd.status", s);
	if (r)
		say("apexd.status=%s: %d", s, r);
	return r;
}

static int copy(const char *from, const char *to)
{
	char b[16384];
	int in = open(from, O_RDONLY | O_CLOEXEC), out = in < 0 ? -1 : open(to, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	ssize_t n = out < 0 ? -1 : 0;
	while (out >= 0 && (n = read(in, b, sizeof(b))) > 0)
		if (write(out, b, static_cast<size_t>(n)) != n) {
			n = -1;
			break;
		}
	int e = errno;
	if (in >= 0)
		close(in);
	if (out >= 0)
		close(out);
	if (n < 0)
		say("%s -> %s: %s", from, to, strerror(e));
	return n < 0;
}

/* ---- the service ---- */
namespace apex = aidl::android::apex;
using ndk::ScopedAStatus;

static std::string attribute(const std::string &element, const char *name)
{
	std::string key = std::string(" ") + name + "=\"";
	size_t a = element.find(key), b = a == std::string::npos ? a : element.find('"', a + key.size());
	return b == std::string::npos ? "" : element.substr(a + key.size(), b - a - key.size());
}

/* apex-info-list.xml, which our disk tool writes from the package's own list */
static std::vector<apex::ApexInfo> modules()
{
	std::vector<apex::ApexInfo> all;
	std::string text;
	char b[16384];
	int fd = open("/nx2/apex/apex-info-list.xml", O_RDONLY | O_CLOEXEC);
	for (ssize_t n; fd >= 0 && (n = read(fd, b, sizeof(b))) > 0;)
		text.append(b, static_cast<size_t>(n));
	if (fd >= 0)
		close(fd);
	for (size_t a = 0; (a = text.find("<apex-info ", a)) != std::string::npos;) {
		size_t end = text.find('>', a);
		std::string e = text.substr(a, end - a);
		apex::ApexInfo i;
		i.moduleName = attribute(e, "moduleName");
		i.modulePath = attribute(e, "modulePath");
		i.preinstalledModulePath = attribute(e, "preinstalledModulePath");
		i.versionCode = atoll(attribute(e, "versionCode").c_str());
		i.versionName = attribute(e, "versionName");
		i.isFactory = i.isActive = true;
		i.partition = attribute(e, "partition") == "SYSTEM_EXT" ? apex::ApexInfo::Partition::SYSTEM_EXT : apex::ApexInfo::Partition::SYSTEM;
		all.push_back(i);
		a = end == std::string::npos ? text.size() : end;
	}
	return all;
}

class service : public apex::BnApexService {
	static ScopedAStatus no(const char *what)
	{
		say("%s refused: the modules are part of the read-only disk", what);
		return ScopedAStatus::fromServiceSpecificErrorWithMessage(1, "the modules are part of the read-only disk");
	}
	static ScopedAStatus ok() { return ScopedAStatus::ok(); }
	template <typename T> static ScopedAStatus none(std::vector<T> *out)
	{
		out->clear();
		return ok();
	}
	using str = std::string;
	using ints = std::vector<int32_t>;
	using strs = std::vector<std::string>;
	using infos = std::vector<apex::ApexInfo>;

public:
	ScopedAStatus getActivePackages(infos *out) override { *out = modules(); return ok(); }
	ScopedAStatus getAllPackages(infos *out) override { *out = modules(); return ok(); }
	/* there never is a session, nothing staged, nothing to undo */
	ScopedAStatus getSessions(std::vector<apex::ApexSessionInfo> *out) override { return none(out); }
	ScopedAStatus getStagedApexInfos(const apex::ApexSessionParams &, infos *out) override { return none(out); }
	ScopedAStatus resumeRevertIfNeeded() override { return ok(); }
	ScopedAStatus recollectPreinstalledData() override { return ok(); }
	ScopedAStatus markBootCompleted() override { return ok(); }
	ScopedAStatus calculateSizeForCompressedApex(const apex::CompressedApexInfoList &, int64_t *out) override { *out = 0; return ok(); }
	ScopedAStatus reserveSpaceForCompressedApex(const apex::CompressedApexInfoList &) override { return ok(); }
	ScopedAStatus destroyDeSnapshots(int32_t) override { return ok(); }
	ScopedAStatus destroyCeSnapshots(int32_t, int32_t) override { return ok(); }
	ScopedAStatus destroyCeSnapshotsNotSpecified(int32_t, const ints &) override { return ok(); }
	/* what would change something */
	ScopedAStatus submitStagedSession(const apex::ApexSessionParams &, apex::ApexInfoList *) override { return no("submitStagedSession"); }
	ScopedAStatus markStagedSessionReady(int32_t) override { return no("markStagedSessionReady"); }
	ScopedAStatus markStagedSessionSuccessful(int32_t) override { return no("markStagedSessionSuccessful"); }
	ScopedAStatus getStagedSessionInfo(int32_t, apex::ApexSessionInfo *) override { return no("getStagedSessionInfo"); }
	ScopedAStatus abortStagedSession(int32_t) override { return no("abortStagedSession"); }
	ScopedAStatus revertActiveSessions() override { return no("revertActiveSessions"); }
	ScopedAStatus snapshotCeData(int32_t, int32_t, const str &) override { return no("snapshotCeData"); }
	ScopedAStatus restoreCeData(int32_t, int32_t, const str &) override { return no("restoreCeData"); }
	ScopedAStatus unstagePackages(const strs &) override { return no("unstagePackages"); }
	ScopedAStatus stagePackages(const strs &) override { return no("stagePackages"); }
	ScopedAStatus installAndActivatePackage(const str &, bool, apex::ApexInfo *) override { return no("installAndActivatePackage"); }
};

static int serve()
{
	auto s = ndk::SharedRefBase::make<service>();
	binder_status_t e = AServiceManager_addService(s->asBinder().get(), "apexservice");
	if (e) {
		say("apexservice: %d", e);
		return 1;
	}
	say("apexservice knows %zu modules", modules().size());
	ABinderProcess_setThreadPoolMaxThreadCount(0);
	ABinderProcess_joinThreadPool();
	return 1;
}

/* a mount over the folder of the empty /apex: it is there from an earlier start */
static bool mounted(const char *path)
{
	struct stat a, b;
	return !stat("/apex", &a) && !stat(path, &b) && a.st_dev != b.st_dev;
}

int main(int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "--unmount-all"))
		return 0;   /* at the end of init: its namespaces go, and the mounts with them */
	if (argc > 1 && !strcmp(argv[1], "--snapshotde"))
		return status("ready") != 0;
	const bool bootstrap = argc > 1 && !strcmp(argv[1], "--bootstrap");
	int good = 0, bad = 0;
	umask(0);
	char before[PROP_VALUE_MAX] = "";
	if (!bootstrap && (!__system_property_get("apexd.status", before) || !*before))
		bad += status("starting") != 0;
	DIR *d = opendir("/nx2/apex");
	if (!d)
		say("/nx2/apex: %s", strerror(errno));
	while (const dirent *e = d ? readdir(d) : nullptr) {
		if (e->d_name[0] == '.' || e->d_type != DT_DIR || strchr(e->d_name, '@'))
			continue;
		std::string from = std::string("/nx2/apex/") + e->d_name, to = std::string("/apex/") + e->d_name;
		if (!bootstrap && mounted(to.c_str())) {
			good++;
			continue;
		}
		if ((mkdir(to.c_str(), 0755) && errno != EEXIST) || mount(from.c_str(), to.c_str(), nullptr, MS_BIND | MS_REC, nullptr)) {
			say("%s: %s", to.c_str(), strerror(errno));
			bad++;
		} else {
			good++;
		}
	}
	if (d)
		closedir(d);
	bad += copy("/nx2/apex/apex-info-list.xml", "/apex/apex-info-list.xml");
	say("%d modules in place, %d errors%s", good, bad, bootstrap ? " (bootstrap)" : "");
	if (!good) {   /* what is there instead? */
		FILE *m = fopen("/proc/self/mountinfo", "re");
		char line[400];
		while (m && fgets(line, sizeof(line), m))
			if (strstr(line, "/mnt") || strstr(line, "apex"))
				say("mount %.*s", static_cast<int>(strcspn(line, "\n")), line);
		if (m)
			fclose(m);
		return 1;
	}
	if (bootstrap)
		return bad != 0;
	/* "ready" stays: it is asked for again after the start */
	char now[PROP_VALUE_MAX] = "";
	if (!__system_property_get("apexd.status", now) || strcmp(now, "ready"))
		bad += status("activated") != 0;
	return bad ? 1 : serve();
}
