/* C++ modules example

   This example code is in the Public Domain (or CC0 licensed, at your option.)

   Unless required by applicable law or agreed to in writing, this
   software is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR
   CONDITIONS OF ANY KIND, either express or implied.
*/

import example_module; // Declared in `example_module.cppm`

/* Inside a .cpp file, app_main function must be declared with C linkage */
extern "C" void app_main()
{
    print_hello_world();
}
