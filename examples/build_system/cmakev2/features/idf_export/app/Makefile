# Build an application with GNU Make and link it with the ESP-IDF library
# exported by idf_export_library(). IDF_EXPORT is the export directory, and
# BUILD_DIR is the directory for main.o and app.elf.
IDF_EXPORT ?= ../build/export/idf_lib
BUILD_DIR ?= build/make
PKG_CONFIG := PKG_CONFIG_PATH=$(IDF_EXPORT) pkg-config

CC := $(shell $(PKG_CONFIG) --variable=cc idf_lib)
CXX := $(shell $(PKG_CONFIG) --variable=cxx idf_lib)
C_RSP := $(shell $(PKG_CONFIG) --variable=c_rsp idf_lib)
# A standalone export needs -iprefix<export directory>/ before @c.rsp.
CFLAGS := $(shell $(PKG_CONFIG) --cflags idf_lib)
LIBS := $(shell $(PKG_CONFIG) --libs idf_lib)

# ESP-IDF links with the C++ compiler.
$(BUILD_DIR)/app.elf: $(BUILD_DIR)/main.o $(IDF_EXPORT)/link.rsp
	$(CXX) $< -o $@ $(LIBS)

$(BUILD_DIR)/main.o: main.c $(C_RSP)
	mkdir -p $(BUILD_DIR)
	$(CC) $(CFLAGS) @$(C_RSP) -c $< -o $@

clean:
	rm -rf $(BUILD_DIR)

.PHONY: clean
