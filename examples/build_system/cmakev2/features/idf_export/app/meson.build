# Build the application with Meson. The machine file from the export has the
# compilers, the compile flags and the pkg-config path, see README.md.
project('app', 'c', 'cpp')
idf_lib = dependency('idf_lib')
# Link with the C++ compiler, as ESP-IDF does.
executable('app.elf', 'main.c', dependencies: idf_lib, link_language: 'cpp')
