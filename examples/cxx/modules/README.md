| Supported Targets | ESP32 | ESP32-C2 | ESP32-C3 | ESP32-C5 | ESP32-C6 | ESP32-C61 | ESP32-H2 | ESP32-H21 | ESP32-H4 | ESP32-P4 | ESP32-S2 | ESP32-S3 | ESP32-S31 |
| ----------------- | ----- | -------- | -------- | -------- | -------- | --------- | -------- | --------- | -------- | -------- | -------- | -------- | --------- |

# Example: C++ Modules

(See the README.md file in the upper level 'examples' directory for more information about examples.)

This example demonstrates usage of C++ Modules.

[example_module.cppm](main/example_module.cppm) declares a module named `example_module`, and exports `void print_hello_world()`, which is implemented in [example_module_impl.cpp](main/example_module_impl.cpp).
This module is imported by [modules_example_main.cpp](main/modules_example_main.cpp).

## How to use example

### Configure the project

To run this example, no additional configuration is necessary.

### Build and Flash

Build the project and flash it to the board, then run monitor tool to view serial output:

```
idf.py -p PORT flash monitor
```

(Replace PORT with the name of the serial port to use.)

(To exit the serial monitor, type ``Ctrl-]``.)

See the Getting Started Guide for full steps to configure and use ESP-IDF to build projects.

## Reference

- [Modules (C++20)](https://en.cppreference.com/cpp/language/modules)
