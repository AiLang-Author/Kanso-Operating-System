/*
 * Copyright 2026 Kanso OS Contributors
 * Distributed under the terms of the MIT License.
 */
#include "Telemetry.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <pwd.h>
#include <sstream>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

namespace {

uint64_t MonotonicNs()
{
	struct timespec ts;
	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
		return 0;
	return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL
		+ static_cast<uint64_t>(ts.tv_nsec);
}

bool ReadFirstLine(const char* path, std::string& out)
{
	std::ifstream f(path);
	if (!f.is_open())
		return false;
	std::getline(f, out);
	return !out.empty();
}

bool ReadInt64File(const char* path, int64_t& out)
{
	std::string line;
	if (!ReadFirstLine(path, line))
		return false;
	char* end = nullptr;
	long long val = std::strtoll(line.c_str(), &end, 10);
	if (end == line.c_str())
		return false;
	out = static_cast<int64_t>(val);
	return true;
}

bool IsDigits(const char* s)
{
	if (!s || !*s)
		return false;
	for (; *s; ++s) {
		if (!std::isdigit(static_cast<unsigned char>(*s)))
			return false;
	}
	return true;
}

// The entry names of a directory. std::filesystem, not readdir(): the Kanso
// include path has Haiku's struct dirent, whose d_name is at another offset
// than glibc's.
std::vector<std::string> ListDirectory(const char* path)
{
	std::vector<std::string> names;
	std::error_code error;
	std::filesystem::directory_iterator it(path, error);
	const std::filesystem::directory_iterator end;
	while (!error && it != end) {
		names.push_back(it->path().filename().string());
		it.increment(error);
	}
	return names;
}

// The program's file name, or the module for "python3 -m module".
std::string ServiceName(const ProcessSample& p)
{
	std::istringstream args(p.cmdline);
	std::string program;
	std::string option;
	std::string module;
	args >> program >> option >> module;
	program = program.substr(program.rfind('/') + 1);
	if (program.rfind("python", 0) == 0 && option == "-m" && !module.empty())
		return module;
	return program.empty() ? p.name : program;
}

std::string LookupUser(uid_t uid)
{
	struct passwd pwd;
	struct passwd* result = nullptr;
	char buf[1024];
	if (getpwuid_r(uid, &pwd, buf, sizeof(buf), &result) == 0 && result != nullptr)
		return std::string(result->pw_name);
	return std::to_string(static_cast<unsigned long>(uid));
}

std::string StateLabel(char code)
{
	switch (code) {
		case 'R': return "running";
		case 'S': return "sleeping";
		case 'D': return "disk wait";
		case 'Z': return "zombie";
		case 'T': return "stopped";
		case 't': return "tracing";
		case 'I': return "idle";
		default:  return std::string(1, code);
	}
}

} // namespace

TelemetryCollector::TelemetryCollector()
{
	long clk = sysconf(_SC_CLK_TCK);
	if (clk > 0)
		fClockTicksPerSec = clk;
	long pg = sysconf(_SC_PAGESIZE);
	if (pg > 0)
		fPageSize = pg;
	CollectStaticInfo();
}

void TelemetryCollector::PushHistory(std::deque<float>& q, float value)
{
	if (q.size() >= kHistoryCapacity)
		q.pop_front();
	q.push_back(value);
}

void TelemetryCollector::CollectStaticInfo()
{
	char host[256] = {};
	if (gethostname(host, sizeof(host) - 1) == 0)
		fHostname = host;
	else
		fHostname = "kanso";

	struct utsname u;
	if (uname(&u) == 0) {
		fKernelVersion = std::string(u.sysname) + " " + u.release;
		fArch = u.machine;
	}

	std::ifstream cpuinfo("/proc/cpuinfo");
	std::string line;
	while (std::getline(cpuinfo, line)) {
		if (line.rfind("model name", 0) == 0) {
			auto pos = line.find(':');
			if (pos != std::string::npos) {
				fCpuModel = line.substr(pos + 1);
				while (!fCpuModel.empty() && fCpuModel[0] == ' ')
					fCpuModel.erase(fCpuModel.begin());
				break;
			}
		}
	}
	if (fCpuModel.empty())
		fCpuModel = "x86_64 Processor";
}

SystemSnapshot TelemetryCollector::Collect()
{
	SystemSnapshot snap;
	snap.generation = ++fGeneration;
	snap.cpuModel = fCpuModel;
	snap.hostname = fHostname;
	snap.kernelVersion = fKernelVersion;
	snap.arch = fArch;

	uint64_t nowNs = MonotonicNs();
	double dtSec = 1.0;
	if (fHasPrev && nowNs > fLastSampleNs) {
		dtSec = static_cast<double>(nowNs - fLastSampleNs) / 1e9;
		if (dtSec < 0.05)
			dtSec = 0.05;
	}
	fLastSampleNs = nowNs;

	CollectCpu(snap, dtSec);
	CollectMemory(snap);
	CollectDisks(snap, dtSec);
	CollectNetwork(snap, dtSec);
	CollectThermalAndEnergy(snap);

	CollectProcesses(snap, dtSec);
	CollectMounts(snap);
	CollectServices(snap);

	fHasPrev = true;

	snap.cpuHistory = fCpuHistory;
	snap.kernelHistory = fKernelHistory;
	snap.tempHistory = fTempHistory;
	snap.memHistory = fMemHistory;
	snap.diskHistory = fDiskHistory;
	snap.netHistory = fNetHistory;
	snap.energyHistory = fEnergyHistory;
	snap.coreHistories = fCoreHistories;
	return snap;
}

void TelemetryCollector::CollectCpu(SystemSnapshot& out, double /*dtSec*/)
{
	std::ifstream f("/proc/stat");
	if (!f.is_open()) {
		out.healthy = false;
		return;
	}

	std::string line;
	std::vector<CpuTicks> cores;
	CpuTicks totalNow;
	bool gotTotal = false;

	while (std::getline(f, line)) {
		if (line.rfind("cpu", 0) != 0)
			continue;
		std::istringstream iss(line);
		std::string label;
		CpuTicks t;
		iss >> label >> t.user >> t.nice >> t.system >> t.idle
			>> t.iowait >> t.irq >> t.softirq >> t.steal;
		if (label == "cpu") {
			totalNow = t;
			gotTotal = true;
		} else if (label.size() > 3 && std::isdigit(static_cast<unsigned char>(label[3]))) {
			cores.push_back(t);
		}
	}

	out.logicalCores = static_cast<uint32_t>(cores.size());
	if (fCoreHistories.size() != cores.size())
		fCoreHistories.resize(cores.size());

	if (gotTotal && fHasPrev) {
		uint64_t totalDiff = totalNow.Total() - fPrevTotalCpu.Total();
		uint64_t idleDiff = totalNow.IdleAll() - fPrevTotalCpu.IdleAll();
		uint64_t sysDiff = (totalNow.system + totalNow.irq + totalNow.softirq)
			- (fPrevTotalCpu.system + fPrevTotalCpu.irq + fPrevTotalCpu.softirq);
		if (totalDiff > 0) {
			out.cpuPercent = std::clamp(
				100.0 * static_cast<double>(totalDiff - idleDiff) / static_cast<double>(totalDiff),
				0.0, 100.0);
			out.kernelPercent = std::clamp(
				100.0 * static_cast<double>(sysDiff) / static_cast<double>(totalDiff),
				0.0, 100.0);
		}
	}
	fPrevTotalCpu = totalNow;

	out.corePercents.resize(cores.size(), 0.0);
	for (size_t i = 0; i < cores.size(); ++i) {
		if (fHasPrev && i < fPrevCoreCpu.size()) {
			uint64_t dTotal = cores[i].Total() - fPrevCoreCpu[i].Total();
			uint64_t dIdle = cores[i].IdleAll() - fPrevCoreCpu[i].IdleAll();
			if (dTotal > 0) {
				out.corePercents[i] = std::clamp(
					100.0 * static_cast<double>(dTotal - dIdle) / static_cast<double>(dTotal),
					0.0, 100.0);
			}
		}
		PushHistory(fCoreHistories[i], static_cast<float>(out.corePercents[i]));
	}
	fPrevCoreCpu = cores;

	PushHistory(fCpuHistory, static_cast<float>(out.cpuPercent));
	PushHistory(fKernelHistory, static_cast<float>(out.kernelPercent));

	// CPU frequency
	int64_t khz = 0;
	if (ReadInt64File("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", khz) && khz > 0) {
		out.cpuFreqMHz = static_cast<double>(khz) / 1000.0;
	} else {
		std::ifstream ci("/proc/cpuinfo");
		std::string l;
		while (std::getline(ci, l)) {
			if (l.rfind("cpu MHz", 0) == 0) {
				auto pos = l.find(':');
				if (pos != std::string::npos) {
					out.cpuFreqMHz = std::strtod(l.c_str() + pos + 1, nullptr);
					break;
				}
			}
		}
	}

	// Loadavg & uptime
	std::ifstream la("/proc/loadavg");
	if (la.is_open())
		la >> out.load1 >> out.load5 >> out.load15;

	std::ifstream up("/proc/uptime");
	if (up.is_open()) {
		double upSec = 0.0;
		up >> upSec;
		if (upSec > 0.0)
			out.uptimeSeconds = static_cast<uint64_t>(upSec);
	}
}

void TelemetryCollector::CollectMemory(SystemSnapshot& out)
{
	std::ifstream f("/proc/meminfo");
	if (!f.is_open())
		return;

	uint64_t memTotalKb = 0, memAvailKb = 0, memFreeKb = 0;
	uint64_t buffersKb = 0, cachedKb = 0, sReclaimableKb = 0;
	uint64_t swapTotalKb = 0, swapFreeKb = 0;

	std::string key;
	uint64_t val = 0;
	std::string unit;
	while (f >> key >> val >> unit) {
		if (key == "MemTotal:") memTotalKb = val;
		else if (key == "MemAvailable:") memAvailKb = val;
		else if (key == "MemFree:") memFreeKb = val;
		else if (key == "Buffers:") buffersKb = val;
		else if (key == "Cached:") cachedKb = val;
		else if (key == "SReclaimable:") sReclaimableKb = val;
		else if (key == "SwapTotal:") swapTotalKb = val;
		else if (key == "SwapFree:") swapFreeKb = val;
	}

	if (memAvailKb == 0)
		memAvailKb = memFreeKb + buffersKb + cachedKb;

	out.memTotalBytes = memTotalKb * 1024ULL;
	out.memAvailableBytes = memAvailKb * 1024ULL;
	out.memUsedBytes = (memTotalKb > memAvailKb) ? (memTotalKb - memAvailKb) * 1024ULL : 0;
	out.memCachedBytes = (cachedKb + sReclaimableKb) * 1024ULL;
	out.memBuffersBytes = buffersKb * 1024ULL;
	out.swapTotalBytes = swapTotalKb * 1024ULL;
	out.swapUsedBytes = (swapTotalKb > swapFreeKb) ? (swapTotalKb - swapFreeKb) * 1024ULL : 0;

	if (out.memTotalBytes > 0) {
		out.memPercent = std::clamp(
			100.0 * static_cast<double>(out.memUsedBytes) / static_cast<double>(out.memTotalBytes),
			0.0, 100.0);
	}
	PushHistory(fMemHistory, static_cast<float>(out.memPercent));
}

void TelemetryCollector::CollectDisks(SystemSnapshot& out, double dtSec)
{
	std::ifstream f("/proc/diskstats");
	if (!f.is_open())
		return;

	uint64_t totalReadBytes = 0;
	uint64_t totalWriteBytes = 0;
	uint64_t totalIoMs = 0;
	uint32_t diskCount = 0;

	std::string line;
	while (std::getline(f, line)) {
		std::istringstream iss(line);
		unsigned int major = 0, minor = 0;
		std::string name;
		uint64_t readsComp = 0, readsMerged = 0, sectorsRead = 0, timeReading = 0;
		uint64_t writesComp = 0, writesMerged = 0, sectorsWritten = 0, timeWriting = 0;
		uint64_t ioInProgress = 0, ioMs = 0;

		if (!(iss >> major >> minor >> name
				>> readsComp >> readsMerged >> sectorsRead >> timeReading
				>> writesComp >> writesMerged >> sectorsWritten >> timeWriting
				>> ioInProgress >> ioMs)) {
			continue;
		}

		// Filter to whole block devices (sd*, vd*, nvme*n*, mmcblk*) excluding partitions/loop/ram
		bool isWhole = false;
		if (name.rfind("nvme", 0) == 0 && name.find('p') == std::string::npos)
			isWhole = true;
		else if ((name.rfind("sd", 0) == 0 || name.rfind("vd", 0) == 0 || name.rfind("hd", 0) == 0)
			&& !std::isdigit(static_cast<unsigned char>(name.back())))
			isWhole = true;
		else if (name.rfind("mmcblk", 0) == 0 && name.find('p') == std::string::npos
			&& name.find("boot") == std::string::npos)
			isWhole = true;

		if (!isWhole)
			continue;

		++diskCount;
		totalReadBytes += sectorsRead * 512ULL;
		totalWriteBytes += sectorsWritten * 512ULL;
		totalIoMs += ioMs;
	}

	out.physicalDiskCount = diskCount;
	out.diskTotalReadBytes = totalReadBytes;
	out.diskTotalWrittenBytes = totalWriteBytes;

	if (fHasPrev && dtSec > 0.0) {
		if (totalReadBytes >= fPrevDiskReadBytes)
			out.diskReadBytesPerSec = static_cast<double>(totalReadBytes - fPrevDiskReadBytes) / dtSec;
		if (totalWriteBytes >= fPrevDiskWriteBytes)
			out.diskWriteBytesPerSec = static_cast<double>(totalWriteBytes - fPrevDiskWriteBytes) / dtSec;
		if (totalIoMs >= fPrevDiskIoMs && diskCount > 0) {
			double ioSec = static_cast<double>(totalIoMs - fPrevDiskIoMs) / 1000.0;
			out.diskActivityPercent = std::clamp((ioSec / dtSec) * 100.0 / diskCount, 0.0, 100.0);
		}
	}

	fPrevDiskReadBytes = totalReadBytes;
	fPrevDiskWriteBytes = totalWriteBytes;
	fPrevDiskIoMs = totalIoMs;
	PushHistory(fDiskHistory, static_cast<float>(out.diskActivityPercent));
}

void TelemetryCollector::CollectNetwork(SystemSnapshot& out, double dtSec)
{
	std::ifstream f("/proc/net/dev");
	if (!f.is_open())
		return;

	std::string line;
	std::getline(f, line); // header 1
	std::getline(f, line); // header 2

	uint64_t totalRx = 0;
	uint64_t totalTx = 0;
	std::vector<std::pair<std::string, std::pair<uint64_t, uint64_t>>> nextPrev;

	while (std::getline(f, line)) {
		auto colon = line.find(':');
		if (colon == std::string::npos)
			continue;
		std::string name = line.substr(0, colon);
		name.erase(0, name.find_first_not_of(" \t"));
		if (name == "lo")
			continue;

		std::istringstream iss(line.substr(colon + 1));
		uint64_t rxBytes = 0, rxPkts = 0, rxErrs = 0, rxDrop = 0, rxFifo = 0, rxFrame = 0, rxComp = 0, rxMcast = 0;
		uint64_t txBytes = 0;
		if (!(iss >> rxBytes >> rxPkts >> rxErrs >> rxDrop >> rxFifo >> rxFrame >> rxComp >> rxMcast >> txBytes))
			continue;

		totalRx += rxBytes;
		totalTx += txBytes;

		NetInterfaceSample nis;
		nis.name = name;
		nis.totalRxBytes = rxBytes;
		nis.totalTxBytes = txBytes;

		for (const auto& prev : fPrevNetIfs) {
			if (prev.first == name && dtSec > 0.0) {
				if (rxBytes >= prev.second.first)
					nis.rxBytesPerSec = static_cast<double>(rxBytes - prev.second.first) / dtSec;
				if (txBytes >= prev.second.second)
					nis.txBytesPerSec = static_cast<double>(txBytes - prev.second.second) / dtSec;
				break;
			}
		}
		out.netInterfaces.push_back(nis);
		nextPrev.push_back({name, {rxBytes, txBytes}});
	}

	fPrevNetIfs = std::move(nextPrev);
	out.netTotalRxBytes = totalRx;
	out.netTotalTxBytes = totalTx;

	if (fHasPrev && dtSec > 0.0) {
		if (totalRx >= fPrevNetRxBytes)
			out.netRxBytesPerSec = static_cast<double>(totalRx - fPrevNetRxBytes) / dtSec;
		if (totalTx >= fPrevNetTxBytes)
			out.netTxBytesPerSec = static_cast<double>(totalTx - fPrevNetTxBytes) / dtSec;
	}
	fPrevNetRxBytes = totalRx;
	fPrevNetTxBytes = totalTx;

	// Scale network history to 0..100 against 10 MB/s baseline for graph display
	double totalBps = out.netRxBytesPerSec + out.netTxBytesPerSec;
	float netPct = static_cast<float>(std::clamp((totalBps / (10.0 * 1024.0 * 1024.0)) * 100.0, 0.0, 100.0));
	PushHistory(fNetHistory, netPct);
}

void TelemetryCollector::CollectThermalAndEnergy(SystemSnapshot& out)
{
	// Thermal zones
	for (const auto& zone : ListDirectory("/sys/class/thermal")) {
		if (zone.rfind("thermal_zone", 0) != 0)
			continue;
		int64_t milliC = 0;
		if (ReadInt64File(("/sys/class/thermal/" + zone + "/temp").c_str(), milliC) && milliC > 0) {
			out.tempCelsius = std::max(out.tempCelsius, static_cast<double>(milliC) / 1000.0);
			out.hasThermal = true;
		}
	}
	PushHistory(fTempHistory, static_cast<float>(std::clamp(out.tempCelsius, 0.0, 110.0)));

	// Power supply
	for (const auto& supply : ListDirectory("/sys/class/power_supply")) {
		std::string base = "/sys/class/power_supply/" + supply;
		int64_t powerUw = 0;
		if (ReadInt64File((base + "/power_now").c_str(), powerUw) && powerUw > 0) {
			out.hasEnergy = true;
			out.powerWatts = static_cast<double>(powerUw) / 1e6;
			out.powerSource = supply;
			break;
		}
		int64_t voltUv = 0, currUa = 0;
		if (ReadInt64File((base + "/voltage_now").c_str(), voltUv)
			&& ReadInt64File((base + "/current_now").c_str(), currUa)
			&& voltUv > 0 && currUa > 0) {
			out.hasEnergy = true;
			out.powerWatts = (static_cast<double>(voltUv) / 1e6)
				* (static_cast<double>(currUa) / 1e6);
			out.powerSource = supply;
			break;
		}
		std::string type;
		if (ReadFirstLine((base + "/type").c_str(), type) && type == "Mains") {
			int64_t online = 0;
			if (ReadInt64File((base + "/online").c_str(), online) && online == 1)
				out.powerSource = "AC Power";
		}
	}
	if (out.powerSource.empty())
		out.powerSource = "AC / Unmetered";
	PushHistory(fEnergyHistory, static_cast<float>(std::clamp(out.powerWatts, 0.0, 100.0)));
}

void TelemetryCollector::CollectProcesses(SystemSnapshot& out, double dtSec)
{
	std::vector<std::pair<int32_t, PrevProc>> nextPrev;
	uint64_t totalThreads = 0;

	for (const auto& entry : ListDirectory("/proc")) {
		if (!IsDigits(entry.c_str()))
			continue;
		int32_t pid = static_cast<int32_t>(std::atoi(entry.c_str()));

		std::string statPath = std::string("/proc/") + entry + "/stat";
		std::string statLine;
		if (!ReadFirstLine(statPath.c_str(), statLine))
			continue;

		auto lparen = statLine.find('(');
		auto rparen = statLine.rfind(')');
		if (lparen == std::string::npos || rparen == std::string::npos || rparen <= lparen)
			continue;

		ProcessSample ps;
		ps.pid = pid;
		ps.name = statLine.substr(lparen + 1, rparen - lparen - 1);

		std::istringstream iss(statLine.substr(rparen + 2));
		char stateChar = '?';
		int32_t ppid = 0, pgrp = 0, session = 0, ttyNr = 0, tpgid = 0;
		uint64_t flags = 0, minflt = 0, cminflt = 0, majflt = 0, cmajflt = 0;
		uint64_t utime = 0, stime = 0;
		int64_t cutime = 0, cstime = 0, priority = 0, niceVal = 0, numThreads = 1, itreal = 0;
		uint64_t starttime = 0, vsize = 0;
		int64_t rssPages = 0;

		if (!(iss >> stateChar >> ppid >> pgrp >> session >> ttyNr >> tpgid
				>> flags >> minflt >> cminflt >> majflt >> cmajflt
				>> utime >> stime >> cutime >> cstime
				>> priority >> niceVal >> numThreads >> itreal
				>> starttime >> vsize >> rssPages)) {
			continue;
		}

		ps.ppid = ppid;
		ps.startTicks = starttime;
		ps.state = StateLabel(stateChar);
		ps.cpuTimeTicks = utime + stime;
		ps.threads = static_cast<int32_t>(numThreads > 0 ? numThreads : 1);
		ps.priority = static_cast<int32_t>(priority);
		ps.vmSizeBytes = vsize;
		ps.rssBytes = (rssPages > 0) ? static_cast<uint64_t>(rssPages) * static_cast<uint64_t>(fPageSize) : 0;
		totalThreads += static_cast<uint64_t>(ps.threads);

		// UID from /proc/<pid>/status
		std::ifstream statusFile(std::string("/proc/") + entry + "/status");
		std::string sline;
		while (std::getline(statusFile, sline)) {
			if (sline.rfind("Uid:", 0) == 0) {
				std::istringstream uiss(sline.substr(4));
				unsigned long uid = 0;
				if (uiss >> uid)
					ps.user = LookupUser(static_cast<uid_t>(uid));
				break;
			}
		}

		// Cmdline
		std::ifstream cmdFile(std::string("/proc/") + entry + "/cmdline", std::ios::binary);
		if (cmdFile.is_open()) {
			std::string raw((std::istreambuf_iterator<char>(cmdFile)), std::istreambuf_iterator<char>());
			for (char& ch : raw) {
				if (ch == '\0')
					ch = ' ';
			}
			while (!raw.empty() && raw.back() == ' ')
				raw.pop_back();
			ps.cmdline = raw;
		}

		// I/O bytes (may be permission-restricted for root processes)
		uint64_t readBytes = 0, writeBytes = 0;
		std::ifstream ioFile(std::string("/proc/") + entry + "/io");
		if (ioFile.is_open()) {
			std::string key;
			uint64_t val = 0;
			while (ioFile >> key >> val) {
				if (key == "read_bytes:") readBytes = val;
				else if (key == "write_bytes:") writeBytes = val;
			}
		}

		// Delta vs previous sample
		for (const auto& prev : fPrevProcs) {
			if (prev.first == pid && prev.second.startTicks == ps.startTicks) {
				if (ps.cpuTimeTicks >= prev.second.cpuTicks && dtSec > 0.0) {
					double procSec = static_cast<double>(ps.cpuTimeTicks - prev.second.cpuTicks)
						/ static_cast<double>(fClockTicksPerSec);
					ps.cpuPercent = std::clamp((procSec / dtSec) * 100.0, 0.0, 100.0 * std::max(1U, out.logicalCores));
				}
				if (readBytes >= prev.second.readBytes && dtSec > 0.0)
					ps.readBytesPerSec = static_cast<double>(readBytes - prev.second.readBytes) / dtSec;
				if (writeBytes >= prev.second.writeBytes && dtSec > 0.0)
					ps.writeBytesPerSec = static_cast<double>(writeBytes - prev.second.writeBytes) / dtSec;
				break;
			}
		}

		PrevProc pp;
		pp.startTicks = ps.startTicks;
		pp.cpuTicks = ps.cpuTimeTicks;
		pp.readBytes = readBytes;
		pp.writeBytes = writeBytes;
		nextPrev.push_back({pid, pp});
		out.processes.push_back(std::move(ps));
	}

	fPrevProcs = std::move(nextPrev);
	out.totalProcesses = out.processes.size();
	out.totalThreads = totalThreads;
	if (out.processes.empty())
		out.healthy = false;
}

void TelemetryCollector::CollectMounts(SystemSnapshot& out)
{
	std::ifstream f("/proc/mounts");
	if (!f.is_open())
		return;

	std::string dev, mnt, fstype, opts;
	int dump = 0, pass = 0;
	while (f >> dev >> mnt >> fstype >> opts >> dump >> pass) {
		if (fstype == "proc" || fstype == "sysfs" || fstype == "devtmpfs"
			|| fstype == "devpts" || fstype == "tmpfs" || fstype == "cgroup"
			|| fstype == "cgroup2" || fstype == "pstore" || fstype == "debugfs"
			|| fstype == "tracefs" || fstype == "securityfs" || fstype == "fusectl"
			|| fstype == "configfs" || fstype == "binfmt_misc") {
			continue;
		}
		struct statvfs sv;
		if (statvfs(mnt.c_str(), &sv) != 0 || sv.f_blocks == 0)
			continue;

		MountSample ms;
		ms.device = dev;
		ms.mountPoint = mnt;
		ms.fsType = fstype;
		ms.totalBytes = static_cast<uint64_t>(sv.f_blocks) * static_cast<uint64_t>(sv.f_frsize);
		ms.availBytes = static_cast<uint64_t>(sv.f_bavail) * static_cast<uint64_t>(sv.f_frsize);
		uint64_t freeBytes = static_cast<uint64_t>(sv.f_bfree) * static_cast<uint64_t>(sv.f_frsize);
		ms.usedBytes = (ms.totalBytes > freeBytes) ? (ms.totalBytes - freeBytes) : 0;
		if (ms.totalBytes > 0)
			ms.usedPercent = 100.0 * static_cast<double>(ms.usedBytes) / static_cast<double>(ms.totalBytes);
		out.mounts.push_back(std::move(ms));
	}
}

// Kanso's services are the children of its kanso-svc daemons: one for the
// machine and one for the signed-in session. Services that are not running
// have no process and are not listed.
void TelemetryCollector::CollectServices(SystemSnapshot& out)
{
	std::vector<int32_t> daemons;
	for (const auto& p : out.processes) {
		if (p.name == "kanso-svc")
			daemons.push_back(p.pid);
	}
	for (const auto& p : out.processes) {
		if (std::find(daemons.begin(), daemons.end(), p.ppid) == daemons.end())
			continue;
		ServiceSample ss;
		ss.name = ServiceName(p);
		ss.running = p.state != "zombie";
		ss.detail = "PID " + std::to_string(p.pid) + ", user " + p.user;
		out.services.push_back(std::move(ss));
	}
	std::sort(out.services.begin(), out.services.end(),
		[](const ServiceSample& a, const ServiceSample& b) { return a.name < b.name; });
}
