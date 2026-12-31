add_executable(midi_kit_tests MidiRosterTest.cpp)
target_include_directories(midi_kit_tests PRIVATE
	${KANSO_SOURCE_DIR}/libs/include/flat
)
target_link_libraries(midi_kit_tests PRIVATE
	kanso_midi kanso_be kanso GTest::gtest_main)
target_compile_options(midi_kit_tests PRIVATE -Wno-multichar)
target_compile_features(midi_kit_tests PRIVATE cxx_std_17)
gtest_discover_tests(midi_kit_tests DISCOVERY_MODE PRE_TEST)
