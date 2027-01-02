file(GLOB SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
set(DESKBAR_POWER ${KANSO_SOURCE_DIR}/servers/registrar/InitControl.cpp)
add_library(kanso_deskbar STATIC ${SOURCES} ${DESKBAR_POWER})
target_include_directories(kanso_deskbar PRIVATE
	${CMAKE_CURRENT_SOURCE_DIR}
	${KANSO_SOURCE_DIR}/libs/include/flat
	${KANSO_SOURCE_DIR}/kits/tracker
	${KANSO_SOURCE_DIR}/kits/support
	${KANSO_SOURCE_DIR}/kits/app
	${KANSO_SOURCE_DIR}/kits/shared
	${KANSO_SOURCE_DIR}/libs/libkanso/fs
)
target_compile_definitions(kanso_deskbar PRIVATE
	KANSO_STATIC_ARCHIVE
	DB_ADDONS
	MOUNT_MENU_IN_DESKBAR
	_INCLUDES_CLASS_DEVICE_MAP=1
	_SUPPORTS_RESOURCES=1
	_SUPPORTS_FEATURE_SCRIPTING=1
	_SHOW_CALENDAR_MENU_WINDOW=1
)
kanso_configure_kit(kanso_deskbar)
target_link_libraries(kanso_deskbar PUBLIC kanso_tracker kanso_interface kanso_shared)

if(KANSO_LINK_PROGRAMS)
	add_executable(Deskbar ${SOURCES} ${DESKBAR_POWER})
	target_include_directories(Deskbar PRIVATE
		${CMAKE_CURRENT_SOURCE_DIR}
		${KANSO_SOURCE_DIR}/libs/include/flat
		${KANSO_SOURCE_DIR}/kits/tracker
		${KANSO_SOURCE_DIR}/kits/support
		${KANSO_SOURCE_DIR}/kits/app
		${KANSO_SOURCE_DIR}/kits/shared
		${KANSO_SOURCE_DIR}/libs/libkanso/fs
	)
	target_compile_definitions(Deskbar PRIVATE
		DB_ADDONS
		MOUNT_MENU_IN_DESKBAR
		_INCLUDES_CLASS_DEVICE_MAP=1
		_SUPPORTS_RESOURCES=1
		_SUPPORTS_FEATURE_SCRIPTING=1
		_SHOW_CALENDAR_MENU_WINDOW=1
	)
	kanso_configure_kit(Deskbar)
	kanso_add_resources(Deskbar Deskbar.rdef icons.rdef MenuIcons.rdef)
endif()

if(KANSO_BUILD_TESTS AND TARGET GTest::gtest_main)
	add_executable(kanso_deskbar_tests tests/JailedAppTest.cpp JailedApp.cpp)
	target_include_directories(kanso_deskbar_tests PRIVATE
		${CMAKE_CURRENT_SOURCE_DIR})
	target_compile_features(kanso_deskbar_tests PRIVATE cxx_std_17)
	target_link_libraries(kanso_deskbar_tests PRIVATE GTest::gtest_main)
	gtest_discover_tests(kanso_deskbar_tests)
endif()
