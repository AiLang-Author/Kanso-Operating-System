find_package(CURL REQUIRED)

add_executable(kpac main.cpp transaction.cpp)
target_compile_features(kpac PRIVATE cxx_std_17)
target_compile_options(kpac PRIVATE -Wall -Wextra)
target_link_libraries(kpac PRIVATE libkpac zstd crypto CURL::libcurl)
if(TARGET libkpac_solv)
	target_link_libraries(kpac PRIVATE libkpac_solv)
endif()
# libkpac_solv is the Buildroot libsolv, so the linker's search starts in
# that sysroot. Host libcurl needs the host libssl, not the sysroot one.
if(NOT CMAKE_CROSSCOMPILING)
	target_link_options(kpac PRIVATE
		"-Wl,-rpath-link,/usr/lib/x86_64-linux-gnu")
endif()

if(KANSO_BUILD_TESTS AND NOT CMAKE_CROSSCOMPILING AND TARGET libkpac_solv)
	add_executable(kpac-transaction-tests
		kpac_transaction_tests.cpp transaction.cpp)
	target_compile_features(kpac-transaction-tests PRIVATE cxx_std_17)
	target_compile_options(kpac-transaction-tests PRIVATE -Wall -Wextra)
	target_link_libraries(kpac-transaction-tests PRIVATE
		libkpac libkpac_solv zstd crypto CURL::libcurl)
	target_link_options(kpac-transaction-tests PRIVATE
		"-Wl,-rpath-link,/usr/lib/x86_64-linux-gnu")
	add_test(NAME kpac_transaction COMMAND kpac-transaction-tests)
endif()
