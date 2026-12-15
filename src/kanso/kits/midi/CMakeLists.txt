# MIDI roster on the Linux sequencer, plus the old BSynth / BMidiSynth
# classes MidiPlayer speaks. The synth is a tone generator. There is no
# midi_server and no soundfont.
add_library(kanso_midi STATIC
	linux/MidiRoster.cpp
	Midi.cpp
	MidiGlue.cpp
	MidiPort.cpp
	MidiSettings.cpp
	MidiStore.cpp
	MidiSynth.cpp
	MidiSynthFile.cpp
	MidiText.cpp
	Samples.cpp
	Synth.cpp
	SoftSynth.cpp)
target_include_directories(kanso_midi PRIVATE
	${KANSO_SOURCE_DIR}/libs/include/flat
	${CMAKE_CURRENT_SOURCE_DIR}
	${KANSO_SOURCE_DIR}/kits/support
	${KANSO_SOURCE_DIR}/kits/app
)
kanso_configure_kit(kanso_midi)
find_library(KANSO_ASOUND asound REQUIRED)
target_link_libraries(kanso_midi PUBLIC kanso_app ${KANSO_ASOUND})
