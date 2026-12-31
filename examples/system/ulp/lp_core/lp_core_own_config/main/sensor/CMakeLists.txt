# The sensor program is built from components for the LP core, against the ULP
# coprocessor runtime, and keeps a configuration of its own in
# main/sensor/sdkconfig.
cmake_minimum_required(VERSION 3.22)

include(ulp_project)

project(${IDF_DEFAULT_PROJECT_NAME} C CXX ASM)

ulp_project_default()
