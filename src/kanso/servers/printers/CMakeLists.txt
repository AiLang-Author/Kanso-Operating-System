# kanso-printers is not a BApplication. It is plain C++ and libcups.
# Without libcups the service is not built, and Kanso prints to files only.
find_package(Threads REQUIRED)
find_library(KANSO_CUPS_LIBRARY cups)
find_path(KANSO_CUPS_INCLUDE_DIR cups/cups.h)
if(KANSO_LINK_PROGRAMS AND KANSO_CUPS_LIBRARY AND KANSO_CUPS_INCLUDE_DIR)
	add_executable(kanso-printers
		PrinterService.cpp
		PrinterNames.cpp
		UsbPrinters.cpp
		${KANSO_SOURCE_DIR}/kits/print/PrinterFinder.cpp
	)
	target_include_directories(kanso-printers PRIVATE
		${CMAKE_CURRENT_SOURCE_DIR}
		${KANSO_SOURCE_DIR}/kits/print
		${KANSO_CUPS_INCLUDE_DIR}
	)
	target_compile_features(kanso-printers PRIVATE cxx_std_17)
	target_compile_options(kanso-printers PRIVATE -Wall -Wextra)
	target_link_libraries(kanso-printers PRIVATE
		${KANSO_CUPS_LIBRARY} Threads::Threads)
else()
	message(STATUS "kanso-printers: libcups not found, service not built")
endif()
