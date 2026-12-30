/*
 * Copyright 2026, Kanso OS.
 * Distributed under the terms of the MIT license.
 *
 * PipeWire device enumeration for Media preferences.
 */
#ifndef PW_DEVICE_LIST_H
#define PW_DEVICE_LIST_H

#include <MediaAddOn.h>
#include <ObjectList.h>

#include <map>
#include <string>
#include <vector>


struct PwNodeEntry {
	int32			id;
	std::string		nodeName;
	std::string		description;
	std::string		mediaClass;
};


class PwDeviceList {
public:
	static	void		FindAudioSinks(BObjectList<dormant_node_info, true>& into);
	static	void		FindAudioSources(BObjectList<dormant_node_info, true>& into);
	static	void		FindVideoSources(BObjectList<dormant_node_info, true>& into);
	static	void		FindVideoSinks(BObjectList<dormant_node_info, true>& into);

	static	std::string	GetDefaultSink();
	static	std::string	GetDefaultSource();
	// The output picked by hand. NULL goes back to the automatic choice.
	static	void		SetChosenSink(const char* nodeName);
	static	bool		HasChosenSink();
	static	void		SetDefaultSource(const char* nodeName);

	static	const char*	NodeNameFromInfo(const dormant_node_info* info);

private:
	static	void		_FindNodes(const char* mediaClass,
							BObjectList<dormant_node_info, true>& into);
	static	std::vector<PwNodeEntry>	_EnumerateNodes();

	static	std::map<int32, std::string>	sIdToNodeName;
};


#endif	// PW_DEVICE_LIST_H
