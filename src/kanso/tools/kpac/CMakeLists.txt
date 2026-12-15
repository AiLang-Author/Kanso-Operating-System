add_executable(kpac main.cpp)
target_compile_features(kpac PRIVATE cxx_std_17)
target_compile_options(kpac PRIVATE -Wall -Wextra)
target_link_libraries(kpac PRIVATE libkpac zstd crypto)
