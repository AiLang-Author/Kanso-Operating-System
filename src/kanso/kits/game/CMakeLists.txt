add_library(kanso_game STATIC
	WindowScreen.cpp
	GameSound.cpp
	GameSoundBuffer.cpp
	GameSoundDevice.cpp
	SimpleGameSound.cpp
	StreamingGameSound.cpp
	FileGameSound.cpp
	PushGameSound.cpp
)
target_include_directories(kanso_game PRIVATE
	${KANSO_SOURCE_DIR}/libs/include/flat
	${KANSO_SOURCE_DIR}/kits/app
	${KANSO_SOURCE_DIR}/kits/interface
	${KANSO_SOURCE_DIR}/kits/support
	${KANSO_SOURCE_DIR}/kits/storage
	${KANSO_SOURCE_DIR}/kits/media
	${KANSO_SOURCE_DIR}/libs/libkanso
	${CMAKE_CURRENT_SOURCE_DIR}
)
kanso_configure_kit(kanso_game)
