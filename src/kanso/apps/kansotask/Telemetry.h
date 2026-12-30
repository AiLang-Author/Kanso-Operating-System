/*
 * Copyright 2026 Kanso OS Contributors
 * Distributed under the terms of the MIT License.
 */
#ifndef KANSO_TASK_TELEMETRY_H
#define KANSO_TASK_TELEMETRY_H

#include "PowerProfiles.h"

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

static const size_t kHistoryCapacity = 120;

struct ProcessSample {
	int32_t pid = 0;
	int32_t ppid = 0;
	uint64_t startTicks = 0;
	std::string name;
	std::string state;
	std::string user;
	std::string cmdline;
	double cpuPercent = 0.0;
	uint64_t cpuTimeTicks = 0;
	uint64_t rssBytes = 0;
	uint64_t vmSizeBytes = 0;
	int32_t threads = 1;
	int32_t priority = 0;
	double readBytesPerSec = 0.0;
	double writeBytesPerSec = 0.0;
};

struct MountSample {
	std::string device;
	std::string mountPoint;
	std::string fsType;
	uint64_t totalBytes = 0;
	uint64_t usedBytes = 0;
	uint64_t availBytes = 0;
	double usedPercent = 0.0;
};

struct ServiceSample {
	std::string name;
	bool running = false;
	std::string detail;
};

struct NetInterfaceSample {
	std::string name;
	double rxBytesPerSec = 0.0;
	double txBytesPerSec = 0.0;
	uint64_t totalRxBytes = 0;
	uint64_t totalTxBytes = 0;
};

struct SystemSnapshot {
	uint64_t generation = 0;
	bool healthy = true;

	// CPU
	double cpuPercent = 0.0;
	double kernelPercent = 0.0;
	std::vector<double> corePercents;
	std::string cpuModel;
	double cpuFreqMHz = 0.0;
	uint32_t logicalCores = 0;
	uint64_t totalProcesses = 0;
	uint64_t totalThreads = 0;
	double load1 = 0.0;
	double load5 = 0.0;
	double load15 = 0.0;
	uint64_t uptimeSeconds = 0;

	// Memory
	uint64_t memTotalBytes = 0;
	uint64_t memAvailableBytes = 0;
	uint64_t memUsedBytes = 0;
	uint64_t memCachedBytes = 0;
	uint64_t memBuffersBytes = 0;
	uint64_t swapTotalBytes = 0;
	uint64_t swapUsedBytes = 0;
	double memPercent = 0.0;

	// Disks
	double diskReadBytesPerSec = 0.0;
	double diskWriteBytesPerSec = 0.0;
	uint64_t diskTotalReadBytes = 0;
	uint64_t diskTotalWrittenBytes = 0;
	double diskActivityPercent = 0.0;
	uint32_t physicalDiskCount = 0;

	// Network
	double netRxBytesPerSec = 0.0;
	double netTxBytesPerSec = 0.0;
	uint64_t netTotalRxBytes = 0;
	uint64_t netTotalTxBytes = 0;
	std::vector<NetInterfaceSample> netInterfaces;

	// Thermals & Energy
	bool hasThermal = false;
	double tempCelsius = 0.0;
	bool hasEnergy = false;
	double powerWatts = 0.0;
	std::string powerSource;
	PowerState power;

	// Host / OS info
	std::string hostname;
	std::string kernelVersion;
	std::string arch;

	// Histories (0..100 for percentages, or scaled values)
	std::deque<float> cpuHistory;
	std::deque<float> kernelHistory;
	std::deque<float> tempHistory;
	std::deque<float> memHistory;
	std::deque<float> diskHistory;
	std::deque<float> netHistory;
	std::deque<float> energyHistory;
	std::vector<std::deque<float>> coreHistories;

	// Lists
	std::vector<ProcessSample> processes;
	std::vector<MountSample> mounts;
	std::vector<ServiceSample> services;
};

class TelemetryCollector {
public:
	TelemetryCollector();
	SystemSnapshot Collect();

private:
	struct CpuTicks {
		uint64_t user = 0;
		uint64_t nice = 0;
		uint64_t system = 0;
		uint64_t idle = 0;
		uint64_t iowait = 0;
		uint64_t irq = 0;
		uint64_t softirq = 0;
		uint64_t steal = 0;

		uint64_t Total() const {
			return user + nice + system + idle + iowait + irq + softirq + steal;
		}
		uint64_t IdleAll() const { return idle + iowait; }
	};

	struct PrevProc {
		uint64_t startTicks = 0;
		uint64_t cpuTicks = 0;
		uint64_t readBytes = 0;
		uint64_t writeBytes = 0;
	};

	void CollectCpu(SystemSnapshot& out, double dtSec);
	void CollectMemory(SystemSnapshot& out);
	void CollectDisks(SystemSnapshot& out, double dtSec);
	void CollectNetwork(SystemSnapshot& out, double dtSec);
	void CollectThermalAndEnergy(SystemSnapshot& out);
	void CollectProcesses(SystemSnapshot& out, double dtSec);
	void CollectMounts(SystemSnapshot& out);
	void CollectServices(SystemSnapshot& out);
	void CollectStaticInfo();

	static void PushHistory(std::deque<float>& q, float value);

	uint64_t fGeneration = 0;
	uint64_t fLastSampleNs = 0;
	CpuTicks fPrevTotalCpu;
	std::vector<CpuTicks> fPrevCoreCpu;
	uint64_t fPrevDiskReadBytes = 0;
	uint64_t fPrevDiskWriteBytes = 0;
	uint64_t fPrevDiskIoMs = 0;
	uint64_t fPrevNetRxBytes = 0;
	uint64_t fPrevNetTxBytes = 0;
	bool fHasPrev = false;

	std::string fCpuModel;
	std::string fHostname;
	std::string fKernelVersion;
	std::string fArch;
	long fClockTicksPerSec = 100;
	long fPageSize = 4096;

	// Ring histories persisted across snapshots
	std::deque<float> fCpuHistory;
	std::deque<float> fKernelHistory;
	std::deque<float> fTempHistory;
	std::deque<float> fMemHistory;
	std::deque<float> fDiskHistory;
	std::deque<float> fNetHistory;
	std::deque<float> fEnergyHistory;
	std::vector<std::deque<float>> fCoreHistories;

	// Per-PID previous counters
	std::vector<std::pair<int32_t, PrevProc>> fPrevProcs;
	std::vector<std::pair<std::string, std::pair<uint64_t, uint64_t>>> fPrevNetIfs;
};

#endif // KANSO_TASK_TELEMETRY_H
