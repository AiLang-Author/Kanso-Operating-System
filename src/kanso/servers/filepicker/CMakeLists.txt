set(_media "${KANSO_SOURCE_DIR}/kits/media")

# Plain Linux code. It must not see libs/include/flat: the dirent.h there
# is Haiku's, and glibc's readdir() fills in another layout.
add_library(kanso_filepicker_copy OBJECT
	JailCopy.cpp
	${_media}/ServiceFd.cpp
)
target_compile_features(kanso_filepicker_copy PRIVATE cxx_std_17)
target_compile_options(kanso_filepicker_copy PRIVATE -Wall -Wextra)
set_target_properties(kanso_filepicker_copy PROPERTIES
	POSITION_INDEPENDENT_CODE ON)

add_library(kanso_filepicker STATIC
	FilePicker.cpp
	$<TARGET_OBJECTS:kanso_filepicker_copy>
)
target_include_directories(kanso_filepicker PRIVATE
	${CMAKE_CURRENT_SOURCE_DIR}
	${KANSO_SOURCE_DIR}/libs/include/flat
	${KANSO_SOURCE_DIR}/libs/libkanso
	${KANSO_SOURCE_DIR}/kits/tracker
	${KANSO_SOURCE_DIR}/kits/interface
	${KANSO_SOURCE_DIR}/kits/storage
	${KANSO_SOURCE_DIR}/kits/app
	${KANSO_SOURCE_DIR}/kits/support
	${_media}
)
target_compile_options(kanso_filepicker PRIVATE -Wall -Wextra)
kanso_configure_kit(kanso_filepicker)

if(KANSO_LINK_PROGRAMS)
	add_executable(kanso-filepicker main.cpp)
	target_compile_features(kanso-filepicker PRIVATE cxx_std_17)
	kanso_add_resources(kanso-filepicker filepicker.rdef)

	# Runs inside a jail. Not installed.
	add_executable(kanso-filepicker-test
		FilePickerTest.cpp
		${_media}/ServiceFd.cpp
	)
	target_include_directories(kanso-filepicker-test PRIVATE ${_media})
	target_compile_features(kanso-filepicker-test PRIVATE cxx_std_17)
endif()

if(KANSO_BUILD_TESTS AND TARGET GTest::gtest_main)
	add_executable(kanso_filepicker_tests
		tests/JailCopyTest.cpp
		JailCopy.cpp
	)
	target_compile_features(kanso_filepicker_tests PRIVATE cxx_std_17)
	target_link_libraries(kanso_filepicker_tests PRIVATE GTest::gtest_main)
	gtest_discover_tests(kanso_filepicker_tests)
endif()

unset(_media)
