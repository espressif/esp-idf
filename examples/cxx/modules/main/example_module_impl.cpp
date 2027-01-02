/* C++ modules example
 *
 * This example code is in the Public Domain (or CC0 licensed, at your option.)
 *
 * Unless required by applicable law or agreed to in writing, this
 * software is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR
 * CONDITIONS OF ANY KIND, either express or implied.
 */

module; // Starts Global module fragment

#include <iostream>

module example_module; // Ends Global module fragment

// Declared in `example_module.cppm`
void print_hello_world()
{
    std::cout << "Hello world" << std::endl;
}
