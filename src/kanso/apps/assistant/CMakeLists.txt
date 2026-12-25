# The door is its own executable. The port glob would link its main
# into Assistant.so beside the mascot.
kanso_port_program(Assistant
	PACKAGE_SUMMARY "Desk assistant"
	EXCLUDE assistant-api.c
)

find_package(CURL REQUIRED)
add_executable(assistant-api assistant-api.c)
target_link_libraries(assistant-api PRIVATE CURL::libcurl)
# KansoShared places this in kanso-bin. KANSO_BIN_DIR does not exist
# until after the app directories are added.
