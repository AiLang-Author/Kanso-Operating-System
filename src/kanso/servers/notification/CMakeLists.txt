# notification_server: shows BNotification popups for the signed-in user.
# Ported from Haiku. kanso_notification holds the settings code the
# Notifications preference panel shares with the server.
add_library(kanso_notification STATIC
	AppUsage.cpp
	NotificationReceived.cpp
	Notifications.cpp
)
target_include_directories(kanso_notification PUBLIC
	${KANSO_SOURCE_DIR}/libs/include/flat
)
set_source_files_properties(NotificationReceived.cpp
	PROPERTIES COMPILE_OPTIONS "-include;time.h")
kanso_configure_kit(kanso_notification)

add_library(kanso_notification_server STATIC
	AppGroupView.cpp
	NotificationServer.cpp
	NotificationView.cpp
	NotificationWindow.cpp
)
target_include_directories(kanso_notification_server PRIVATE
	${CMAKE_CURRENT_SOURCE_DIR}
	${KANSO_SOURCE_DIR}/libs/include/flat
)
kanso_configure_kit(kanso_notification_server)

if(KANSO_LINK_PROGRAMS)
	add_executable(notification_server main.cpp)
	target_compile_features(notification_server PRIVATE cxx_std_17)
	kanso_add_resources(notification_server notification_server.rdef)
endif()
