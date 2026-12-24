#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "image/kanso_static_addon.h"
#include "thread/team.h"

#include "core/IdTable.h"

#include <OS.h>

#include <dlfcn.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <link.h>
#include <pthread.h>
#include <stdio.h>
#include <sys/auxv.h>
#include <sys/stat.h>
#include <syslog.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <utility>
#include <vector>

/* dlerror() after dlopen fails. The ELF pre-check handles the common cases
 * before dlopen; this maps the text dlopen still returns:
 *   "undefined symbol"                         -> B_MISSING_SYMBOL
 *   "invalid ELF" / "file too short" /
 *   "wrong ELF class" / bad magic              -> B_NOT_AN_EXECUTABLE
 *   "Permission denied"                        -> B_PERMISSION_DENIED
 *   "cannot allocate memory"                   -> B_NO_MEMORY
 *   "cannot open shared object" / "No such file" -> B_MISSING_LIBRARY
 *   "position-independent executable"          -> B_NOT_AN_EXECUTABLE
 *   anything else                              -> B_ERROR
 * A PIE app is not dlopened. See resolve_app_module(): its DT_NEEDED and
 * RUNPATH name the module under lib/kanso/apps. A PIE with no such module
 * is B_NOT_AN_EXECUTABLE and is logged from load_add_on only.
 * Pre-check: ENOENT -> B_MISSING_LIBRARY, EACCES -> B_PERMISSION_DENIED,
 * not a regular file or not an ELF64 ET_DYN/ET_EXEC -> B_NOT_AN_EXECUTABLE.
 *
 * Hook order: glibc runs ELF constructors inside dlopen, before we return.
 * We then call initialize_before(id) and initialize_after(id). On the last
 * unload we call terminate_before(id) and terminate_after(id) while the
 * object is still mapped, then dlclose (ELF destructors). One image_id per
 * path; init hooks run once, term hooks once, dlclose once per load.
 * A hook is used only when that image defines it. dlsym also searches
 * libraries the image links, and libbe defines these four names, so a
 * raw dlsym would run libbe's hooks for every add-on.
 * get_nth_image_symbol walks SHT_DYNSYM (stable, not hash-bucket order).
 */

namespace {

struct Image {
	image_id id = -1;
	image_type type = B_LIBRARY_IMAGE;
	int32 sequence = 0;
	int32 init_order = 0;
	void (*init_routine)() = nullptr;
	void (*term_routine)() = nullptr;
	dev_t device = 0;
	ino_t node = 0;
	std::string name;
	// File whose dynsym is read. Empty means `name`. A loaded app module
	// keeps the caller's executable in `name` and the mapped .so here.
	std::string elf_path;
	void* text = nullptr;
	void* data = nullptr;
	int32 text_size = 0;
	int32 data_size = 0;
	int32 api_version = B_KANSO_VERSION;
	int32 abi = B_KANSO_ABI;
	uintptr_t base_key = 0;
	uintptr_t bias = 0;
	void* handle = nullptr;
	kanso_static_add_on_lookup lookup = nullptr;
	int refcount = 0;
	bool add_on = false;
	bool hooks_ran = false;
};

struct State {
	std::recursive_mutex mu;
	kanso::IdTable<Image> ids;
	std::map<uintptr_t, image_id> by_base;
	std::vector<std::pair<std::string, kanso_static_add_on_lookup>> registry;
	int32 next_sequence = 1;
};

// fork() copies this table, including a mutex locked by a thread that
// does not exist in the child and a map that thread may have been
// updating. The next walk loads a non-canonical node pointer: general
// protection fault, error 0. The child installs an empty table and does
// not delete the inherited one. The next lookup rebuilds it from the
// objects mapped in the child.
std::atomic<State*> gState{nullptr};

void
AbandonImagesInChild()
{
	State* fresh = new (std::nothrow) State();
	if (fresh == nullptr)
		return;
	gState.store(fresh, std::memory_order_release);
}

void
EnsureState()
{
	if (gState.load(std::memory_order_acquire) != nullptr)
		return;
	// Unlocked once published. The child replaces the pointer before
	// any later call, and does not lock this mutex.
	static std::mutex initMu;
	std::lock_guard<std::mutex> lock(initMu);
	if (gState.load(std::memory_order_relaxed) != nullptr)
		return;
	// glibc registers its malloc handler first. Child handlers run in
	// registration order, so this one may allocate.
	pthread_atfork(nullptr, nullptr, AbandonImagesInChild);
	gState.store(new State(), std::memory_order_release);
}

State&
state()
{
	EnsureState();
	return *gState.load(std::memory_order_acquire);
}

struct ImagesEarly {
	ImagesEarly() { EnsureState(); }
} gImagesEarly;

status_t
posix_error()
{
	return B_FROM_POSIX_ERROR(errno);
}

int32
clamp_span(uintptr_t lo, uintptr_t hi)
{
	if (hi <= lo)
		return 0;
	uintptr_t span = hi - lo;
	if (span > static_cast<uintptr_t>(INT32_MAX))
		return INT32_MAX;
	return static_cast<int32>(span);
}

bool
current_team(team_id team)
{
	return team == B_CURRENT_TEAM || team == static_cast<team_id>(kanso::Team());
}

bool
hidden_symbol(const char* name)
{
	return strcmp(name, B_INIT_BEFORE_FUNCTION_NAME) == 0
		|| strcmp(name, B_INIT_AFTER_FUNCTION_NAME) == 0
		|| strcmp(name, B_TERM_BEFORE_FUNCTION_NAME) == 0
		|| strcmp(name, B_TERM_AFTER_FUNCTION_NAME) == 0;
}

bool
type_ok(int32 request, unsigned st_type)
{
	if (request == B_SYMBOL_TYPE_ANY)
		return true;
	if (request == B_SYMBOL_TYPE_TEXT)
		return st_type == STT_FUNC || st_type == STT_GNU_IFUNC;
	if (request == B_SYMBOL_TYPE_DATA) {
		return st_type == STT_OBJECT || st_type == STT_FUNC
			|| st_type == STT_GNU_IFUNC || st_type == STT_COMMON
			|| st_type == STT_TLS;
	}
	return false;
}

bool
static_type_ok(int32 request, int32 actual)
{
	if (request == B_SYMBOL_TYPE_ANY || actual == B_SYMBOL_TYPE_ANY)
		return true;
	if (request == B_SYMBOL_TYPE_TEXT)
		return actual == B_SYMBOL_TYPE_TEXT;
	if (request == B_SYMBOL_TYPE_DATA)
		return actual == B_SYMBOL_TYPE_DATA || actual == B_SYMBOL_TYPE_TEXT;
	return false;
}

int32
kanso_type(unsigned st_type)
{
	if (st_type == STT_FUNC || st_type == STT_GNU_IFUNC)
		return B_SYMBOL_TYPE_TEXT;
	if (st_type == STT_OBJECT || st_type == STT_COMMON || st_type == STT_TLS)
		return B_SYMBOL_TYPE_DATA;
	return B_SYMBOL_TYPE_ANY;
}

status_t
map_dlerror(const char* error)
{
	if (error == nullptr)
		return B_ERROR;
	if (strstr(error, "undefined symbol") != nullptr)
		return B_MISSING_SYMBOL;
	if (strstr(error, "invalid ELF") != nullptr
		|| strstr(error, "file too short") != nullptr
		|| strstr(error, "wrong ELF class") != nullptr
		|| strstr(error, "Exec format error") != nullptr) {
		return B_NOT_AN_EXECUTABLE;
	}
	if (strstr(error, "Permission denied") != nullptr)
		return B_PERMISSION_DENIED;
	if (strstr(error, "cannot allocate memory") != nullptr)
		return B_NO_MEMORY;
	if (strstr(error, "cannot open shared object") != nullptr
		|| strstr(error, "No such file") != nullptr) {
		return B_MISSING_LIBRARY;
	}
	if (strstr(error, "position-independent executable") != nullptr)
		return B_NOT_AN_EXECUTABLE;
	return B_ERROR;
}

status_t
check_elf_file(const char* path)
{
	struct stat st;
	if (stat(path, &st) != 0) {
		if (errno == ENOENT)
			return B_MISSING_LIBRARY;
		if (errno == EACCES)
			return B_PERMISSION_DENIED;
		return posix_error();
	}
	if (!S_ISREG(st.st_mode))
		return B_NOT_AN_EXECUTABLE;

	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		if (errno == EACCES)
			return B_PERMISSION_DENIED;
		if (errno == ENOENT)
			return B_MISSING_LIBRARY;
		return posix_error();
	}
	Elf64_Ehdr eh;
	ssize_t got = read(fd, &eh, sizeof(eh));
	close(fd);
	if (got < static_cast<ssize_t>(SELFMAG)
		|| memcmp(eh.e_ident, ELFMAG, SELFMAG) != 0) {
		return B_NOT_AN_EXECUTABLE;
	}
	if (got != static_cast<ssize_t>(sizeof(eh))
		|| eh.e_ident[EI_CLASS] != ELFCLASS64
		|| eh.e_ident[EI_DATA] != ELFDATA2LSB
		|| (eh.e_type != ET_DYN && eh.e_type != ET_EXEC)) {
		return B_NOT_AN_EXECUTABLE;
	}
	return B_OK;
}

struct Snap {
	uintptr_t bias = 0;
	uintptr_t base_key = 0;
	uintptr_t text_lo = 0;
	uintptr_t text_hi = 0;
	uintptr_t data_lo = 0;
	uintptr_t data_hi = 0;
	bool have_text = false;
	bool have_data = false;
	uintptr_t init_addr = 0;
	uintptr_t fini_addr = 0;
	char name[PATH_MAX] = {};
};

int
phdr_callback(struct dl_phdr_info* info, size_t, void* data)
{
	auto* snaps = static_cast<std::vector<Snap>*>(data);
	Snap snap;
	snap.bias = static_cast<uintptr_t>(info->dlpi_addr);
	bool have_base = false;
	for (int i = 0; i < info->dlpi_phnum; i++) {
		const ElfW(Phdr)& ph = info->dlpi_phdr[i];
		if (ph.p_type == PT_LOAD) {
			uintptr_t start = snap.bias + static_cast<uintptr_t>(ph.p_vaddr);
			uintptr_t end = start + static_cast<uintptr_t>(ph.p_memsz);
			if (!have_base || start < snap.base_key) {
				snap.base_key = start;
				have_base = true;
			}
			bool exec = (ph.p_flags & PF_X) != 0;
			bool write = (ph.p_flags & PF_W) != 0;
			if (exec || !write) {
				if (!snap.have_text || start < snap.text_lo)
					snap.text_lo = start;
				if (!snap.have_text || end > snap.text_hi)
					snap.text_hi = end;
				snap.have_text = true;
			} else {
				if (!snap.have_data || start < snap.data_lo)
					snap.data_lo = start;
				if (!snap.have_data || end > snap.data_hi)
					snap.data_hi = end;
				snap.have_data = true;
			}
		} else if (ph.p_type == PT_DYNAMIC && ph.p_filesz >= sizeof(Elf64_Dyn)) {
			auto* dyn = reinterpret_cast<const Elf64_Dyn*>(
				snap.bias + static_cast<uintptr_t>(ph.p_vaddr));
			size_t count = static_cast<size_t>(ph.p_filesz) / sizeof(Elf64_Dyn);
			if (count > 4096)
				count = 4096;
			for (size_t n = 0; n < count; n++) {
				if (dyn[n].d_tag == DT_NULL)
					break;
				if (dyn[n].d_tag == DT_INIT)
					snap.init_addr = snap.bias
						+ static_cast<uintptr_t>(dyn[n].d_un.d_ptr);
				else if (dyn[n].d_tag == DT_FINI)
					snap.fini_addr = snap.bias
						+ static_cast<uintptr_t>(dyn[n].d_un.d_ptr);
			}
		}
	}
	if (!have_base)
		snap.base_key = snap.bias;
	if (info->dlpi_name != nullptr && info->dlpi_name[0] != '\0') {
		size_t n = 0;
		while (info->dlpi_name[n] != '\0' && n + 1 < sizeof(snap.name)) {
			snap.name[n] = info->dlpi_name[n];
			n++;
		}
		snap.name[n] = '\0';
	}
	snaps->push_back(snap);
	return 0;
}

void
decorate(Snap& snap)
{
	if (snap.name[0] == '\0') {
		char exe[PATH_MAX];
		ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
		if (n > 0) {
			exe[n] = '\0';
			char canon[PATH_MAX];
			if (realpath(exe, canon) != nullptr)
				snprintf(snap.name, sizeof(snap.name), "%s", canon);
			else
				snprintf(snap.name, sizeof(snap.name), "%s", exe);
		}
		return;
	}
	char canon[PATH_MAX];
	if (realpath(snap.name, canon) != nullptr)
		snprintf(snap.name, sizeof(snap.name), "%s", canon);
}

bool
is_app_snap(const Snap& snap)
{
	if (snap.name[0] == '\0')
		return true;
	char exe[PATH_MAX];
	ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
	if (n <= 0)
		return false;
	exe[n] = '\0';
	char canon[PATH_MAX];
	const char* path = realpath(exe, canon) != nullptr ? canon : exe;
	return strcmp(path, snap.name) == 0;
}

bool
is_system_snap(const Snap& snap)
{
	if (strstr(snap.name, "linux-vdso") != nullptr
		|| strstr(snap.name, "ld-linux") != nullptr
		|| strstr(snap.name, "[vdso]") != nullptr) {
		return true;
	}
	unsigned long base = getauxval(AT_BASE);
	return base != 0 && snap.bias == static_cast<uintptr_t>(base);
}

// How load_add_on opens a path.
enum class AppModule {
	Direct,
	Module,
	Reject,
};

void
report_pie_rejected(const char* path)
{
	const char* text =
		"load_add_on: position-independent executable has no unique "
		"module under lib/kanso/apps";
	syslog(LOG_ERR, "%s: %s", text, path != nullptr ? path : "");
	fprintf(stderr, "%s: %s\n", text, path != nullptr ? path : "");
}

bool
is_app_module_path(const std::string& path)
{
	const std::string marker = "/lib/kanso/apps";
	std::string::size_type slash = path.rfind('/');
	if (slash == std::string::npos || slash == 0)
		return false;
	std::string dir = path.substr(0, slash);
	if (dir.size() < marker.size())
		return false;
	return dir.compare(dir.size() - marker.size(), marker.size(), marker) == 0;
}

std::string
expand_origin(const std::string& token, const std::string& origin)
{
	std::string out;
	out.reserve(token.size() + origin.size());
	for (std::string::size_type i = 0; i < token.size();) {
		if (token.compare(i, 9, "${ORIGIN}") == 0) {
			out += origin;
			i += 9;
		} else if (token.compare(i, 7, "$ORIGIN") == 0) {
			out += origin;
			i += 7;
		} else {
			out.push_back(token[i]);
			i++;
		}
	}
	return out;
}

void
split_colon(const std::string& text, std::vector<std::string>& out)
{
	std::string::size_type start = 0;
	while (start <= text.size()) {
		std::string::size_type colon = text.find(':', start);
		if (colon == std::string::npos)
			colon = text.size();
		if (colon > start)
			out.emplace_back(text, start, colon - start);
		if (colon == text.size())
			break;
		start = colon + 1;
	}
}

off_t
vaddr_to_offset(const Elf64_Phdr* ph, int count, uint64_t vaddr)
{
	for (int i = 0; i < count; i++) {
		if (ph[i].p_type != PT_LOAD)
			continue;
		uint64_t start = ph[i].p_vaddr;
		uint64_t end = start + ph[i].p_filesz;
		if (vaddr >= start && vaddr < end)
			return static_cast<off_t>(ph[i].p_offset + (vaddr - start));
	}
	return -1;
}

// A position-independent executable is not a shared object glibc will
// dlopen. Ported apps name their module in DT_NEEDED and point RUNPATH
// (RPATH only when RUNPATH is absent) at a directory whose path ends in
// lib/kanso/apps. Exactly one resolved regular file there is the module.
// Zero or several is Reject. Anything that is not a PIE is Direct.
// `report` is true only for load_add_on. Discovery of Deskbar, Tracker,
// and the servers must stay quiet: those PIEs have no app module.
AppModule
resolve_app_module(const char* path, std::string& module_out, bool report)
{
	module_out.clear();
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return AppModule::Direct;

	Elf64_Ehdr eh;
	if (pread(fd, &eh, sizeof(eh), 0) != static_cast<ssize_t>(sizeof(eh))
		|| memcmp(eh.e_ident, ELFMAG, SELFMAG) != 0
		|| eh.e_phnum == 0 || eh.e_phnum > 128
		|| eh.e_phentsize != sizeof(Elf64_Phdr)) {
		close(fd);
		return AppModule::Direct;
	}
	std::vector<Elf64_Phdr> ph(eh.e_phnum);
	ssize_t ph_bytes = static_cast<ssize_t>(eh.e_phnum * sizeof(Elf64_Phdr));
	if (pread(fd, ph.data(), ph_bytes, static_cast<off_t>(eh.e_phoff))
			!= ph_bytes) {
		close(fd);
		return AppModule::Direct;
	}
	const Elf64_Phdr* dynamic = nullptr;
	for (const Elf64_Phdr& one : ph) {
		if (one.p_type == PT_DYNAMIC) {
			dynamic = &one;
			break;
		}
	}
	if (dynamic == nullptr || dynamic->p_filesz < sizeof(Elf64_Dyn)
		|| dynamic->p_filesz > 1024 * 1024
		|| dynamic->p_filesz % sizeof(Elf64_Dyn) != 0) {
		close(fd);
		return AppModule::Direct;
	}
	size_t ndyn = static_cast<size_t>(dynamic->p_filesz / sizeof(Elf64_Dyn));
	std::vector<Elf64_Dyn> dyn(ndyn);
	ssize_t dyn_bytes = static_cast<ssize_t>(ndyn * sizeof(Elf64_Dyn));
	if (pread(fd, dyn.data(), dyn_bytes, static_cast<off_t>(dynamic->p_offset))
			!= dyn_bytes) {
		close(fd);
		return AppModule::Direct;
	}

	bool pie = false;
	uint64_t str_vaddr = 0;
	uint64_t str_size = 0;
	bool have_str = false;
	bool have_runpath = false;
	bool have_rpath = false;
	uint64_t runpath_off = 0;
	uint64_t rpath_off = 0;
	std::vector<uint64_t> needed_off;
	for (const Elf64_Dyn& entry : dyn) {
		if (entry.d_tag == DT_NULL)
			break;
		if (entry.d_tag == DT_FLAGS_1)
			pie = (entry.d_un.d_val & DF_1_PIE) != 0;
		else if (entry.d_tag == DT_STRTAB) {
			str_vaddr = entry.d_un.d_ptr;
			have_str = true;
		} else if (entry.d_tag == DT_STRSZ) {
			str_size = entry.d_un.d_val;
		} else if (entry.d_tag == DT_NEEDED) {
			needed_off.push_back(entry.d_un.d_val);
		} else if (entry.d_tag == DT_RUNPATH) {
			runpath_off = entry.d_un.d_val;
			have_runpath = true;
		} else if (entry.d_tag == DT_RPATH) {
			rpath_off = entry.d_un.d_val;
			have_rpath = true;
		}
	}
	if (!pie) {
		close(fd);
		return AppModule::Direct;
	}
	if (!have_str || str_size == 0 || str_size > 8u * 1024u * 1024u) {
		close(fd);
		if (report)
			report_pie_rejected(path);
		return AppModule::Reject;
	}
	off_t str_off = vaddr_to_offset(ph.data(), static_cast<int>(ph.size()),
		str_vaddr);
	if (str_off < 0) {
		close(fd);
		if (report)
			report_pie_rejected(path);
		return AppModule::Reject;
	}
	std::vector<char> strtab(static_cast<size_t>(str_size) + 1);
	if (pread(fd, strtab.data(), static_cast<size_t>(str_size), str_off)
			!= static_cast<ssize_t>(str_size)) {
		close(fd);
		if (report)
			report_pie_rejected(path);
		return AppModule::Reject;
	}
	close(fd);
	strtab[static_cast<size_t>(str_size)] = '\0';

	auto dyn_string = [&](uint64_t off) -> const char* {
		if (off >= str_size)
			return nullptr;
		return strtab.data() + off;
	};

	std::string origin_dir;
	std::string full(path);
	std::string::size_type slash = full.rfind('/');
	if (slash == std::string::npos)
		origin_dir = ".";
	else if (slash == 0)
		origin_dir = "/";
	else
		origin_dir = full.substr(0, slash);

	std::vector<std::string> dirs;
	const char* path_text = nullptr;
	if (have_runpath)
		path_text = dyn_string(runpath_off);
	else if (have_rpath)
		path_text = dyn_string(rpath_off);
	if (path_text != nullptr) {
		std::vector<std::string> raw;
		split_colon(path_text, raw);
		for (const std::string& one : raw) {
			std::string expanded = expand_origin(one, origin_dir);
			if (!expanded.empty())
				dirs.push_back(std::move(expanded));
		}
	}

	std::vector<std::string> hits;
	for (uint64_t off : needed_off) {
		const char* soname = dyn_string(off);
		if (soname == nullptr || soname[0] == '\0')
			continue;
		for (const std::string& dir : dirs) {
			std::string candidate = dir;
			if (candidate.back() != '/')
				candidate.push_back('/');
			candidate += soname;
			struct stat st;
			if (stat(candidate.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
				continue;
			char canon[PATH_MAX];
			if (realpath(candidate.c_str(), canon) == nullptr)
				continue;
			if (!is_app_module_path(canon))
				continue;
			hits.emplace_back(canon);
		}
	}
	std::sort(hits.begin(), hits.end());
	hits.erase(std::unique(hits.begin(), hits.end()), hits.end());
	if (hits.size() != 1) {
		if (report)
			report_pie_rejected(path);
		return AppModule::Reject;
	}
	module_out = hits[0];
	return AppModule::Module;
}

// The mapped file is this process's own app module. Public name is then
// the thin executable, so our_image and SetToImage open its resources.
// No log: a PIE server simply has no module.
bool
self_app_module(const std::string& mapped_real, std::string& exe_real)
{
	static bool cached = false;
	static bool have = false;
	static std::string exe;
	static std::string module;
	if (!cached) {
		cached = true;
		char link[PATH_MAX];
		ssize_t n = readlink("/proc/self/exe", link, sizeof(link) - 1);
		if (n > 0) {
			link[n] = '\0';
			char canon[PATH_MAX];
			if (realpath(link, canon) != nullptr)
				exe = canon;
			else
				exe = link;
			std::string mod;
			if (resolve_app_module(exe.c_str(), mod, false) == AppModule::Module) {
				module = std::move(mod);
				have = true;
			}
		}
	}
	if (!have || mapped_real != module)
		return false;
	exe_real = exe;
	return true;
}

void
fill_new_image(Image& image, Snap snap)
{
	decorate(snap);
	image.bias = snap.bias;
	image.base_key = snap.base_key;
	image.elf_path = snap.name;
	image.name = snap.name;
	if (snap.have_text) {
		image.text = reinterpret_cast<void*>(snap.text_lo);
		image.text_size = clamp_span(snap.text_lo, snap.text_hi);
	}
	if (snap.have_data) {
		image.data = reinterpret_cast<void*>(snap.data_lo);
		image.data_size = clamp_span(snap.data_lo, snap.data_hi);
	}
	if (snap.init_addr != 0) {
		image.init_routine = reinterpret_cast<void (*)()>(snap.init_addr);
	}
	if (snap.fini_addr != 0) {
		image.term_routine = reinterpret_cast<void (*)()>(snap.fini_addr);
	}
	// Type comes from the file that was mapped. Rewriting the public name
	// of an app module to the executable must not make the .so look like
	// B_APP_IMAGE, and must not relabel some other team's module.
	if (is_app_snap(snap))
		image.type = B_APP_IMAGE;
	else if (is_system_snap(snap))
		image.type = B_SYSTEM_IMAGE;
	else
		image.type = B_LIBRARY_IMAGE;
	std::string exe;
	if (!image.elf_path.empty() && self_app_module(image.elf_path, exe))
		image.name = exe;
	struct stat st;
	if (!image.name.empty() && stat(image.name.c_str(), &st) == 0) {
		image.device = st.st_dev;
		image.node = st.st_ino;
	}
	image.sequence = state().next_sequence++;
	image.init_order = image.sequence;
	image.api_version = B_KANSO_VERSION;
	image.abi = B_KANSO_ABI;
}

void
ensure_discovered()
{
	std::vector<Snap> snaps;
	snaps.reserve(64);
	dl_iterate_phdr(phdr_callback, &snaps);

	std::vector<image_id> drop;
	int32 cookie = 0;
	while (std::shared_ptr<Image> image = state().ids.NextAfter(&cookie)) {
		if (image->lookup != nullptr)
			continue;
		if (image->add_on && image->refcount > 0)
			continue;
		bool live = false;
		for (const Snap& snap : snaps) {
			if (snap.base_key == image->base_key) {
				live = true;
				break;
			}
		}
		if (!live)
			drop.push_back(image->id);
	}
	for (image_id id : drop) {
		std::shared_ptr<Image> image = state().ids.Lookup(id);
		if (image != nullptr)
			state().by_base.erase(image->base_key);
		state().ids.Remove(id);
	}

	for (const Snap& snap : snaps) {
		if (state().by_base.find(snap.base_key) != state().by_base.end())
			continue;
		auto image = std::make_shared<Image>();
		fill_new_image(*image, snap);
		int32 id = state().ids.Add(image);
		if (id < 0)
			continue;
		image->id = id;
		state().by_base[snap.base_key] = id;
	}
}

std::shared_ptr<Image>
find_by_bias(uintptr_t bias, const std::string& path)
{
	std::shared_ptr<Image> fallback;
	int32 cookie = 0;
	while (std::shared_ptr<Image> image = state().ids.NextAfter(&cookie)) {
		if (image->lookup != nullptr || image->bias != bias)
			continue;
		if (!path.empty() && image->name == path)
			return image;
		fallback = image;
	}
	return fallback;
}

std::string
basename_of(const std::string& path)
{
	size_t slash = path.rfind('/');
	if (slash == std::string::npos)
		return path;
	return path.substr(slash + 1);
}

kanso_static_add_on_lookup
find_registry(const char* path)
{
	std::string full(path);
	std::string base = basename_of(full);
	kanso_static_add_on_lookup exact = nullptr;
	kanso_static_add_on_lookup base_hit = nullptr;
	kanso_static_add_on_lookup suffix_hit = nullptr;
	for (const auto& entry : state().registry) {
		if (entry.first == full)
			exact = entry.second;
		else if (entry.first == base)
			base_hit = entry.second;
		else if (full.size() > entry.first.size()
			&& full[full.size() - entry.first.size() - 1] == '/'
			&& full.compare(full.size() - entry.first.size(),
				entry.first.size(), entry.first) == 0) {
			suffix_hit = entry.second;
		}
	}
	if (exact != nullptr)
		return exact;
	if (base_hit != nullptr)
		return base_hit;
	return suffix_hit;
}

std::shared_ptr<Image>
find_static(kanso_static_add_on_lookup lookup)
{
	int32 cookie = 0;
	while (std::shared_ptr<Image> image = state().ids.NextAfter(&cookie)) {
		if (image->lookup == lookup && image->add_on)
			return image;
	}
	return nullptr;
}

using hook_fn = void (*)(image_id);

status_t symbol_from_image(Image& image, const char* name, int32 symbol_type,
	void** location);

void
call_hook(Image& image, const char* name)
{
	void* address = nullptr;
	if (image.lookup != nullptr) {
		kanso_static_symbol symbol;
		symbol.address = nullptr;
		symbol.type = 0;
		if (image.lookup(name, &symbol) != B_OK || symbol.address == nullptr)
			return;
		if (symbol.type != B_SYMBOL_TYPE_TEXT
			&& symbol.type != B_SYMBOL_TYPE_ANY) {
			return;
		}
		address = symbol.address;
	} else if (symbol_from_image(image, name, B_SYMBOL_TYPE_TEXT, &address)
			!= B_OK) {
		return;
	}
	if (address == nullptr)
		return;
	reinterpret_cast<hook_fn>(address)(image.id);
}

void
run_init_hooks(Image& image)
{
	if (image.hooks_ran)
		return;
	call_hook(image, B_INIT_BEFORE_FUNCTION_NAME);
	call_hook(image, B_INIT_AFTER_FUNCTION_NAME);
	image.hooks_ran = true;
}

void
copy_name(char* dest, const std::string& name)
{
	size_t n = name.size();
	if (n >= MAXPATHLEN)
		n = MAXPATHLEN - 1;
	memcpy(dest, name.data(), n);
	dest[n] = '\0';
}

void
fill_info(const Image& image, image_info* info)
{
	memset(info, 0, sizeof(*info));
	info->id = image.id;
	info->type = image.type;
	info->sequence = image.sequence;
	info->init_order = image.init_order;
	info->init_routine = image.init_routine;
	info->term_routine = image.term_routine;
	info->device = image.device;
	info->node = image.node;
	copy_name(info->name, image.name);
	info->text = image.text;
	info->data = image.data;
	info->text_size = image.text_size;
	info->data_size = image.data_size;
	info->api_version = image.api_version;
	info->abi = image.abi;
}

struct DefinedSymbol {
	std::string name;
	unsigned char st_type = 0;
	void* address = nullptr;
};

status_t
read_defined_symbols(const Image& image, std::vector<DefinedSymbol>& out)
{
	const std::string& file = image.elf_path.empty() ? image.name : image.elf_path;
	if (image.lookup != nullptr || file.empty())
		return B_BAD_INDEX;
	int fd = open(file.c_str(), O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return B_BAD_INDEX;
	Elf64_Ehdr eh;
	if (pread(fd, &eh, sizeof(eh), 0) != static_cast<ssize_t>(sizeof(eh))
		|| memcmp(eh.e_ident, ELFMAG, SELFMAG) != 0
		|| eh.e_ident[EI_CLASS] != ELFCLASS64
		|| eh.e_shoff == 0
		|| eh.e_shentsize < sizeof(Elf64_Shdr)
		|| eh.e_shnum == 0
		|| eh.e_shnum > 10000) {
		close(fd);
		return B_BAD_INDEX;
	}
	std::vector<Elf64_Shdr> sections(eh.e_shnum);
	ssize_t bytes = static_cast<ssize_t>(eh.e_shnum) * eh.e_shentsize;
	if (eh.e_shentsize != sizeof(Elf64_Shdr)
		|| pread(fd, sections.data(), bytes, static_cast<off_t>(eh.e_shoff))
			!= bytes) {
		close(fd);
		return B_BAD_INDEX;
	}
	const Elf64_Shdr* dyn = nullptr;
	for (const Elf64_Shdr& section : sections) {
		if (section.sh_type == SHT_DYNSYM) {
			dyn = &section;
			break;
		}
	}
	if (dyn == nullptr || dyn->sh_link >= eh.e_shnum
		|| dyn->sh_entsize < sizeof(Elf64_Sym)
		|| dyn->sh_size / dyn->sh_entsize == 0
		|| dyn->sh_size / dyn->sh_entsize > 1000000) {
		close(fd);
		return B_BAD_INDEX;
	}
	size_t count = dyn->sh_size / dyn->sh_entsize;
	std::vector<Elf64_Sym> symbols(count);
	ssize_t sym_bytes = static_cast<ssize_t>(count * sizeof(Elf64_Sym));
	if (pread(fd, symbols.data(), sym_bytes, static_cast<off_t>(dyn->sh_offset))
			!= sym_bytes) {
		close(fd);
		return B_BAD_INDEX;
	}
	const Elf64_Shdr& strings = sections[dyn->sh_link];
	if (strings.sh_size > 64 * 1024 * 1024) {
		close(fd);
		return B_BAD_INDEX;
	}
	std::vector<char> strtab(static_cast<size_t>(strings.sh_size) + 1);
	if (strings.sh_size > 0
		&& pread(fd, strtab.data(), static_cast<size_t>(strings.sh_size),
			static_cast<off_t>(strings.sh_offset))
			!= static_cast<ssize_t>(strings.sh_size)) {
		close(fd);
		return B_BAD_INDEX;
	}
	close(fd);
	strtab[strings.sh_size] = '\0';

	for (const Elf64_Sym& symbol : symbols) {
		if (symbol.st_name == 0 || symbol.st_name >= strings.sh_size)
			continue;
		if (symbol.st_shndx == SHN_UNDEF)
			continue;
		unsigned bind = ELF64_ST_BIND(symbol.st_info);
		unsigned st_type = ELF64_ST_TYPE(symbol.st_info);
		if (bind != STB_GLOBAL && bind != STB_WEAK && bind != STB_GNU_UNIQUE)
			continue;
		if (st_type == STT_SECTION || st_type == STT_FILE)
			continue;
		const char* name = strtab.data() + symbol.st_name;
		if (name[0] == '\0')
			continue;
		DefinedSymbol defined;
		defined.name = name;
		defined.st_type = static_cast<unsigned char>(st_type);
		if (symbol.st_shndx == SHN_ABS) {
			defined.address = reinterpret_cast<void*>(
				static_cast<uintptr_t>(symbol.st_value));
		} else {
			defined.address = reinterpret_cast<void*>(
				image.bias + static_cast<uintptr_t>(symbol.st_value));
		}
		out.push_back(std::move(defined));
	}
	return B_OK;
}

bool
same_path(const char* left_path, const std::string& right_path)
{
	if (left_path == nullptr || right_path.empty())
		return false;
	if (strcmp(left_path, right_path.c_str()) == 0)
		return true;
	char left[PATH_MAX];
	char right[PATH_MAX];
	if (realpath(left_path, left) != nullptr
		&& realpath(right_path.c_str(), right) != nullptr) {
		return strcmp(left, right) == 0;
	}
	return false;
}

bool
same_object(const Dl_info& info, const Image& image)
{
	uintptr_t fbase = reinterpret_cast<uintptr_t>(info.dli_fbase);
	if (fbase == image.bias || fbase == image.base_key)
		return true;
	if (info.dli_fname == nullptr)
		return false;
	// elf_path is the mapped object. name may be the thin executable.
	if (same_path(info.dli_fname, image.elf_path))
		return true;
	return same_path(info.dli_fname, image.name);
}

image_id
load_static(const char* path, kanso_static_add_on_lookup lookup)
{
	std::shared_ptr<Image> existing = find_static(lookup);
	if (existing != nullptr) {
		existing->refcount++;
		return existing->id;
	}
	auto image = std::make_shared<Image>();
	image->type = B_ADD_ON_IMAGE;
	image->name = path;
	image->lookup = lookup;
	image->add_on = true;
	image->refcount = 1;
	image->base_key = reinterpret_cast<uintptr_t>(lookup);
	image->sequence = state().next_sequence++;
	image->init_order = image->sequence;
	image->api_version = B_KANSO_VERSION;
	image->abi = B_KANSO_ABI;
	int32 id = state().ids.Add(image);
	if (id < 0)
		return B_NO_MEMORY;
	image->id = id;
	run_init_hooks(*image);
	return id;
}

image_id
load_add_on_locked(const char* path)
{
	if (path == nullptr || path[0] == '\0')
		return B_BAD_VALUE;

	kanso_static_add_on_lookup lookup = find_registry(path);
	if (lookup != nullptr)
		return load_static(path, lookup);

	status_t elf = check_elf_file(path);
	if (elf != B_OK)
		return elf;

	std::string module;
	AppModule kind = resolve_app_module(path, module, true);
	if (kind == AppModule::Reject)
		return B_NOT_AN_EXECUTABLE;
	const char* open_path = kind == AppModule::Module ? module.c_str() : path;

	void* handle = dlopen(open_path, RTLD_NOW | RTLD_LOCAL);
	if (handle == nullptr) {
		const char* error = dlerror();
		status_t status = map_dlerror(error);
		if (status == B_NOT_AN_EXECUTABLE && error != nullptr
			&& strstr(error, "position-independent executable") != nullptr) {
			report_pie_rejected(path);
		}
		return status;
	}

	struct link_map* map = nullptr;
	if (dlinfo(handle, RTLD_DI_LINKMAP, &map) != 0 || map == nullptr) {
		dlclose(handle);
		return B_ERROR;
	}
	uintptr_t bias = static_cast<uintptr_t>(map->l_addr);

	char resolved[PATH_MAX];
	std::string canon;
	if (realpath(path, resolved) != nullptr)
		canon = resolved;

	ensure_discovered();
	std::shared_ptr<Image> found = find_by_bias(bias, canon);
	if (found == nullptr) {
		dlclose(handle);
		return B_ERROR;
	}
	if (found->add_on && found->handle != nullptr) {
		found->refcount++;
		return found->id;
	}
	found->handle = handle;
	found->type = B_ADD_ON_IMAGE;
	found->add_on = true;
	if (found->refcount < 1)
		found->refcount = 1;
	// Callers, BAppFileInfo, and SetToImage see the path they passed.
	// Dynsym stays on the mapped module when that is a different file.
	if (!canon.empty())
		found->name = canon;
	if (kind == AppModule::Module && !module.empty())
		found->elf_path = module;
	struct stat st;
	if (stat(found->name.c_str(), &st) == 0) {
		found->device = st.st_dev;
		found->node = st.st_ino;
	}
	run_init_hooks(*found);
	return found->id;
}

status_t
unload_add_on_locked(image_id id)
{
	std::shared_ptr<Image> image = state().ids.Lookup(id);
	if (image == nullptr)
		return B_BAD_IMAGE_ID;
	if (!image->add_on)
		return B_BAD_VALUE;
	if (image->refcount == 0)
		return B_OK;
	if (image->refcount > 1) {
		image->refcount--;
		if (image->handle != nullptr)
			dlclose(image->handle);
		return B_OK;
	}
	image->refcount = 0;
	if (image->hooks_ran) {
		image->hooks_ran = false;
		call_hook(*image, B_TERM_BEFORE_FUNCTION_NAME);
		call_hook(*image, B_TERM_AFTER_FUNCTION_NAME);
	}
	void* handle = image->handle;
	image->handle = nullptr;
	image->add_on = false;
	if (handle != nullptr)
		dlclose(handle);
	state().by_base.erase(image->base_key);
	state().ids.Remove(id);
	return B_OK;
}

status_t
symbol_from_image(Image& image, const char* name, int32 symbol_type,
	void** location)
{
	if (image.lookup != nullptr) {
		kanso_static_symbol symbol;
		symbol.address = nullptr;
		symbol.type = 0;
		status_t status = image.lookup(name, &symbol);
		if (status != B_OK)
			return status == B_ENTRY_NOT_FOUND ? status : B_ENTRY_NOT_FOUND;
		if (symbol.address == nullptr)
			return B_ENTRY_NOT_FOUND;
		if (!static_type_ok(symbol_type, symbol.type))
			return B_BAD_VALUE;
		*location = symbol.address;
		return B_OK;
	}

	void* address = nullptr;
	unsigned st_type = STT_NOTYPE;
	bool have_type = false;
	if (image.handle != nullptr)
		address = dlsym(image.handle, name);
	if (address != nullptr) {
		Dl_info info;
		ElfW(Sym)* sym = nullptr;
		if (dladdr1(address, &info, reinterpret_cast<void**>(&sym),
				RTLD_DL_SYMENT) != 0
			&& sym != nullptr && same_object(info, image)) {
			st_type = ELF64_ST_TYPE(sym->st_info);
			have_type = true;
		} else if (sym != nullptr && !same_object(info, image)) {
			address = nullptr;
			have_type = false;
		}
	}
	if (address == nullptr || !have_type) {
		std::vector<DefinedSymbol> symbols;
		if (read_defined_symbols(image, symbols) == B_OK) {
			for (const DefinedSymbol& defined : symbols) {
				if (defined.name != name)
					continue;
				if (address == nullptr)
					address = defined.address;
				if (!have_type) {
					st_type = defined.st_type;
					have_type = true;
				}
				break;
			}
		}
	}
	if (address == nullptr)
		return B_ENTRY_NOT_FOUND;
	if (!have_type || !type_ok(symbol_type, st_type))
		return B_BAD_VALUE;
	*location = address;
	return B_OK;
}

}  // namespace

extern "C" void
kanso_register_static_add_on(const char* name, kanso_static_add_on_lookup lookup)
{
	if (name == nullptr || name[0] == '\0')
		return;
	try {
		std::lock_guard<std::recursive_mutex> guard(state().mu);
		auto& registry = state().registry;
		for (auto it = registry.begin(); it != registry.end(); ++it) {
			if (it->first == name) {
				registry.erase(it);
				break;
			}
		}
		if (lookup != nullptr)
			registry.emplace_back(name, lookup);
	} catch (const std::bad_alloc&) {
	}
}

extern "C" image_id
load_add_on(const char* path)
{
	try {
		std::lock_guard<std::recursive_mutex> guard(state().mu);
		return load_add_on_locked(path);
	} catch (const std::bad_alloc&) {
		return B_NO_MEMORY;
	}
}

extern "C" status_t
unload_add_on(image_id image)
{
	try {
		std::lock_guard<std::recursive_mutex> guard(state().mu);
		return unload_add_on_locked(image);
	} catch (const std::bad_alloc&) {
		return B_NO_MEMORY;
	}
}

extern "C" status_t
get_image_symbol(image_id image, const char* name, int32 symbol_type,
	void** _symbolLocation)
{
	if (name == nullptr || _symbolLocation == nullptr)
		return B_BAD_VALUE;
	if (symbol_type != B_SYMBOL_TYPE_TEXT && symbol_type != B_SYMBOL_TYPE_DATA
		&& symbol_type != B_SYMBOL_TYPE_ANY) {
		return B_BAD_VALUE;
	}
	if (hidden_symbol(name))
		return B_BAD_VALUE;
	try {
		std::lock_guard<std::recursive_mutex> guard(state().mu);
		std::shared_ptr<Image> found = state().ids.Lookup(image);
		if (found == nullptr)
			return B_BAD_IMAGE_ID;
		return symbol_from_image(*found, name, symbol_type, _symbolLocation);
	} catch (const std::bad_alloc&) {
		return B_NO_MEMORY;
	}
}

extern "C" status_t
get_nth_image_symbol(image_id image, int32 n, char* nameBuffer,
	int32* _nameLength, int32* _symbolType, void** _symbolLocation)
{
	if (n < 0)
		return B_BAD_INDEX;
	try {
		std::lock_guard<std::recursive_mutex> guard(state().mu);
		std::shared_ptr<Image> found = state().ids.Lookup(image);
		if (found == nullptr)
			return B_BAD_IMAGE_ID;
		if (found->lookup != nullptr)
			return B_BAD_INDEX;
		std::vector<DefinedSymbol> symbols;
		status_t status = read_defined_symbols(*found, symbols);
		if (status != B_OK)
			return status;
		if (static_cast<size_t>(n) >= symbols.size())
			return B_BAD_INDEX;
		const DefinedSymbol& symbol = symbols[static_cast<size_t>(n)];
		if (nameBuffer != nullptr && _nameLength != nullptr && *_nameLength > 0) {
			size_t capacity = static_cast<size_t>(*_nameLength);
			size_t copy = symbol.name.size();
			if (copy >= capacity)
				copy = capacity - 1;
			memcpy(nameBuffer, symbol.name.data(), copy);
			nameBuffer[copy] = '\0';
		}
		if (_nameLength != nullptr) {
			*_nameLength = symbol.name.size() > static_cast<size_t>(INT32_MAX)
				? INT32_MAX
				: static_cast<int32>(symbol.name.size());
		}
		if (_symbolType != nullptr)
			*_symbolType = kanso_type(symbol.st_type);
		if (_symbolLocation != nullptr)
			*_symbolLocation = symbol.address;
		return B_OK;
	} catch (const std::bad_alloc&) {
		return B_NO_MEMORY;
	}
}

extern "C" status_t
_get_image_info(image_id image, image_info* info, size_t size)
{
	if (info == nullptr || size != sizeof(image_info))
		return B_BAD_VALUE;
	try {
		std::lock_guard<std::recursive_mutex> guard(state().mu);
		std::shared_ptr<Image> found = state().ids.Lookup(image);
		if (found == nullptr)
			return B_ENTRY_NOT_FOUND;
		fill_info(*found, info);
		return B_OK;
	} catch (const std::bad_alloc&) {
		return B_NO_MEMORY;
	}
}

extern "C" status_t
_get_next_image_info(team_id team, int32* cookie, image_info* info, size_t size)
{
	if (cookie == nullptr || info == nullptr || size != sizeof(image_info))
		return B_BAD_VALUE;
	if (!current_team(team))
		return B_BAD_TEAM_ID;
	try {
		std::lock_guard<std::recursive_mutex> guard(state().mu);
		ensure_discovered();
		std::shared_ptr<Image> found = state().ids.NextAfter(cookie);
		if (found == nullptr)
			return B_ENTRY_NOT_FOUND;
		fill_info(*found, info);
		return B_OK;
	} catch (const std::bad_alloc&) {
		return B_NO_MEMORY;
	}
}
