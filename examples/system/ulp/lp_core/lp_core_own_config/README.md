| Supported Targets | ESP32-C6 |
| ----------------- | -------- |

# LP Core Program with Its Own Configuration

This example builds a program for the LP core with components and a
configuration of its own. The example uses Build System v2, in which
`ulp_subproject_add()` gives a ULP program a configuration of its own.

The sensor program under `main/sensor` is built from components for the LP core,
against the ULP coprocessor runtime. `main/CMakeLists.txt` adds it with
`ulp_subproject_add()`, so one `idf.py build` builds both the application and the
sensor program, which goes into `build/subprojects/sensor`. The sensor
program's binary is embedded into the application image, and the application
loads it and starts the LP core.

## What the sensor program has of its own

- Components. `main/sensor/components/sample_buffer` is part of the sensor
  program.
- Configuration. `sample_buffer` declares `CONFIG_SENSOR_SAMPLE_RATE_HZ`, and
  `main/sensor/sdkconfig` stores its value. `idf.py sensor-menuconfig`, run in
  this directory, opens the sensor program's configuration.
- Defaults. `main/sensor/sdkconfig.defaults` sets the sample rate.
- Dependencies. `main/sensor/main/idf_component.yml` lists a component from the
  ESP Component Registry. The component is fetched into
  `main/sensor/managed_components` and compiled for the LP core. The sensor
  program lists the component to show how a ULP program depends on a component
  from the ESP Component Registry.
- Linker fragments. `sample_buffer.lf` places the sample buffer in the
  `.sensor_samples` section of the sensor program. `ldgen` resolves it when
  the sensor program is linked, against `main/sensor/main/sensor_sections.ld.in`.

The application's `sdkconfig.defaults` sets the config options of the ULP
coprocessor. The sensor program imports the config options that it shares with
the application, such as `CONFIG_ULP_COPROC_RESERVE_MEM`, from the
application's configuration.

## Build and run

```
idf.py set-target esp32c6
idf.py build
idf.py flash monitor
```

Example output.

```
I (216) main_task: Started on CPU0
I (226) main_task: Calling app_main()
application: sensor samples at 100 Hz
application: sensor buffer holds 100 samples
application: sensor checksum 4950
I (326) main_task: Returned from app_main()
```

See [ULP LP Core Coprocessor Programming](../../../../../docs/en/api-reference/system/ulp-lp-core.rst)
and [Subprojects](../../../../../docs/en/api-guides/build-system-v2/subprojects.rst).
