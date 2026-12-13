# Network services v2 (BPrivate::Network::BHttpSession) on libcurl.
# Its classes share names with the services kit in kits/network
# (BHttpRequest, BHttpResult), as in Haiku, so it is its own archive and
# never goes into libbnetapi. Its headers are private, under
# include/kanso/private/netservices2, ahead of the flat directory that
# holds the services kit's HttpRequest.h. An app that wants it links
# kanso_netservices2 and does not link the services kit.
file(GLOB SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
add_library(kanso_netservices2 STATIC ${SOURCES})
target_include_directories(kanso_netservices2 BEFORE PUBLIC
	${KANSO_SOURCE_DIR}/libs/include/kanso/private/netservices2
)
target_include_directories(kanso_netservices2 PRIVATE
	${KANSO_SOURCE_DIR}/libs/include/flat
	${KANSO_SOURCE_DIR}/kits/support
	${KANSO_SOURCE_DIR}/kits/app
)
kanso_configure_kit(kanso_netservices2)
find_package(CURL REQUIRED)
target_link_libraries(kanso_netservices2 PUBLIC
	kanso_app
	kanso_shared
	CURL::libcurl
)
