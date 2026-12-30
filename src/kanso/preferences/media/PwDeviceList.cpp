/*
 * Copyright 2026, Kanso OS.
 * Distributed under the terms of the MIT license.
 *
 * PipeWire device enumeration for Media preferences.
 */


#include "PwDeviceList.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <KansoSessionPaths.h>


void
PwDeviceList::FindAudioSinks(BObjectList<dormant_node_info, true>& into)
{
	_FindNodes("Audio/Sink", into);
}


void
PwDeviceList::FindAudioSources(BObjectList<dormant_node_info, true>& into)
{
	_FindNodes("Audio/Source", into);
}


void
PwDeviceList::FindVideoSources(BObjectList<dormant_node_info, true>& into)
{
	_FindNodes("Video/Source", into);
}


void
PwDeviceList::FindVideoSinks(BObjectList<dormant_node_info, true>& into)
{
	_FindNodes("Video/Sink", into);
}


std::string
PwDeviceList::GetDefaultSink()
{
	kanso_session::EnsureRuntimeEnv();
	std::string path = kanso_session::RuntimeFile("kanso-default.sink");
	FILE* f = fopen(path.c_str(), "r");
	if (f == NULL)
		return std::string();

	char buf[256];
	buf[0] = '\0';
	if (fgets(buf, sizeof(buf), f) != NULL)
		buf[strcspn(buf, "\r\n")] = '\0';
	fclose(f);
	return std::string(buf);
}


std::string
PwDeviceList::GetDefaultSource()
{
	kanso_session::EnsureRuntimeEnv();
	std::string path = kanso_session::RuntimeFile("kanso-default.source");
	FILE* f = fopen(path.c_str(), "r");
	if (f == NULL)
		return std::string();

	char buf[256];
	buf[0] = '\0';
	if (fgets(buf, sizeof(buf), f) != NULL)
		buf[strcspn(buf, "\r\n")] = '\0';
	fclose(f);
	return std::string(buf);
}


void
PwDeviceList::SetChosenSink(const char* nodeName)
{
	// kanso-audio-policy reads this file and moves the sound. It alone writes
	// kanso-default.sink, which tells it where the streams are linked now.
	std::string path = kanso_session::AudioFile("override");
	std::string tmp = path + ".kanso-new";
	FILE* f = fopen(tmp.c_str(), "w");
	if (f == NULL)
		return;
	bool ok = fprintf(f, "%s\n", nodeName != NULL ? nodeName : "-") > 0;
	if (fclose(f) != 0 || !ok || rename(tmp.c_str(), path.c_str()) != 0)
		unlink(tmp.c_str());
}


bool
PwDeviceList::HasChosenSink()
{
	FILE* f = fopen(kanso_session::AudioFile("override").c_str(), "r");
	if (f == NULL)
		return false;
	char buf[256];
	buf[0] = '\0';
	if (fgets(buf, sizeof(buf), f) != NULL)
		buf[strcspn(buf, "\r\n")] = '\0';
	fclose(f);
	return buf[0] != '\0' && strcmp(buf, "-") != 0;
}


void
PwDeviceList::SetDefaultSource(const char* nodeName)
{
	kanso_session::EnsureRuntimeEnv();
	std::string path = kanso_session::RuntimeFile("kanso-default.source");
	FILE* f = fopen(path.c_str(), "w");
	if (f != NULL) {
		fprintf(f, "%s\n", nodeName);
		fclose(f);
	}
}


std::map<int32, std::string> PwDeviceList::sIdToNodeName;


const char*
PwDeviceList::NodeNameFromInfo(const dormant_node_info* info)
{
	if (info == NULL)
		return NULL;
	auto it = sIdToNodeName.find(info->addon);
	if (it == sIdToNodeName.end())
		return NULL;
	return it->second.c_str();
}


void
PwDeviceList::_FindNodes(const char* mediaClass,
	BObjectList<dormant_node_info, true>& into)
{
	std::vector<PwNodeEntry> nodes = _EnumerateNodes();
	for (const auto& entry : nodes) {
		if (entry.mediaClass != mediaClass)
			continue;

		dormant_node_info* info = new dormant_node_info();
		info->addon = entry.id;
		info->flavor_id = 0;
		strlcpy(info->name, entry.description.c_str(), B_MEDIA_NAME_LENGTH);
		sIdToNodeName[entry.id] = entry.nodeName;
		into.AddItem(info);
	}
}


std::vector<PwNodeEntry>
PwDeviceList::_EnumerateNodes()
{
	std::vector<PwNodeEntry> result;

	// pw-cli finds the daemon through XDG_RUNTIME_DIR.
	kanso_session::EnsureRuntimeEnv();
	FILE* pipe = popen("pw-cli ls Node 2>/dev/null", "r");
	if (pipe == NULL)
		return result;

	PwNodeEntry current;
	current.id = -1;
	char line[512];

	while (fgets(line, sizeof(line), pipe) != NULL) {
		line[strcspn(line, "\r\n")] = '\0';

		// New node: "	id <N>, type PipeWire:Interface:Node/3"
		int nodeId = -1;
		if (sscanf(line, "\tid %d, type", &nodeId) == 1) {
			if (current.id >= 0 && !current.mediaClass.empty()
					&& !current.nodeName.empty()) {
				result.push_back(current);
			}
			current = PwNodeEntry();
			current.id = nodeId;
			continue;
		}

		// Property lines: " 		key = value" (two tabs + key = value)
		const char* p = line;
		while (*p == ' ' || *p == '\t')
			p++;

		const char* eq = strstr(p, " = ");
		if (eq == NULL)
			continue;

		std::string key(p, eq - p);
		const char* val = eq + 3;
		// Strip quotes
		std::string value;
		if (val[0] == '"') {
			val++;
			const char* end = strrchr(val, '"');
			if (end != NULL)
				value.assign(val, end - val);
			else
				value = val;
		} else {
			value = val;
		}

		if (key == "node.name")
			current.nodeName = value;
		else if (key == "node.description")
			current.description = value;
		else if (key == "media.class")
			current.mediaClass = value;
	}

	// Last node
	if (current.id >= 0 && !current.mediaClass.empty()
			&& !current.nodeName.empty()) {
		result.push_back(current);
	}

	pclose(pipe);
	return result;
}
