find_package(PkgConfig REQUIRED)
pkg_check_modules(LIBDRM REQUIRED libdrm)

add_library(kanso_hw STATIC
	PixelConvert.cpp
	FramebufferPick.cpp
	FBDevice.cpp
	ConsoleGuard.cpp
	DeviceBroker.cpp
	DRMPick.cpp
	DRMDevice.cpp
	KeyMap.cpp
	EventAssembler.cpp
	EvdevDevice.cpp
	InputManager.cpp
)
target_include_directories(kanso_hw PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(kanso_hw PRIVATE ${LIBDRM_INCLUDE_DIRS})
target_link_libraries(kanso_hw PUBLIC ${LIBDRM_LIBRARIES})
target_compile_features(kanso_hw PUBLIC cxx_std_17)
target_compile_options(kanso_hw PRIVATE -Wall -Wextra)
# The link probe links this archive into a shared object. The objects have
# to be position-independent or that link fails on R_X86_64_PC32.
set_target_properties(kanso_hw PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(KANSO_BUILD_TESTS)
	add_executable(kanso_hw_tests
		tests/PixelConvertTest.cpp
		tests/FramebufferModeTest.cpp
		tests/KeyMapTest.cpp
		tests/EventAssemblerTest.cpp
		tests/PointerTrackerTest.cpp
		tests/EvdevDrainTest.cpp
		tests/DRMImportTest.cpp
		tests/HW_HardwareTest.cpp
	)
	target_link_libraries(kanso_hw_tests PRIVATE kanso_hw GTest::gtest_main)
	# DRMImportTest includes the libdrm headers itself.
	target_include_directories(kanso_hw_tests PRIVATE ${LIBDRM_INCLUDE_DIRS})
	target_compile_definitions(kanso_hw_tests PRIVATE
		KANSO_FIRST_NIC="${CMAKE_SOURCE_DIR}/scripts/kanso-first-nic.sh"
		KANSO_INSTALL="${CMAKE_SOURCE_DIR}/scripts/kanso-install.sh")
	target_compile_features(kanso_hw_tests PRIVATE cxx_std_17)
	target_compile_options(kanso_hw_tests PRIVATE -Wall -Wextra)
	include(GoogleTest)
	gtest_discover_tests(kanso_hw_tests)
endif()
