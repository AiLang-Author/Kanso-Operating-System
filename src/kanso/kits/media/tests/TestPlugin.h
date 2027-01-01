#ifndef TEST_PLUGIN_H
#define TEST_PLUGIN_H


// What TestPlugin.cpp does. The test program defines it, and the plug-in finds
// it there when it is loaded.
struct TestPluginState {
	bool	refuseSeek;
	float	frameRate;
	int		liveSources;
};

extern TestPluginState gTestPluginState;


#endif	// TEST_PLUGIN_H
