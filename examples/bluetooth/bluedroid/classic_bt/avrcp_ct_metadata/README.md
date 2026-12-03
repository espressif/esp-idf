| Supported Targets | ESP32 | ESP32-S31 |
| ----------------- | ----- | --------- |

AVRCP-CT-METADATA EXAMPLE
======================

This is the example of API implementing Audio/Video Remote Control Profile to get metadata.

## Required components

- [bt_app_core_utils](../common/bt_app_core_utils)
- [bredr_app_common_utils](../common/bredr_app_common_utils)
- [a2dp_sink_common_utils](../common/a2dp_utils/a2dp_sink_common_utils)
- [a2dp_sink_int_codec_utils](../common/a2dp_utils/a2dp_sink_int_codec_utils)
- [a2dp_sink_ext_codec_utils](../common/a2dp_utils/a2dp_sink_ext_codec_utils)
- [avrcp_common_utils](../common/avrcp_utils/avrcp_common_utils)
- [avrcp_metadata_utils](../common/avrcp_utils/avrcp_metadata_utils)

```
+---------------------------------------------------+---------------------+
|                avrcp_metadata_utils               |                     |
+---------------------------------------------------+                     |
|                 avrcp_common_utils                |                     |
+-------------------------+-------------------------+                     |
|a2dp_sink_int_codec_utils|a2dp_sink_ext_codec_utils|  bt_app_core_utils  |
+-------------------------+-------------------------+                     |
|               a2dp_sink_common_utils              |                     |
+---------------------------------------------------+                     |
|               bredr_app_common_utils              |                     |
+---------------------------------------------------+---------------------+
```

Detailed information can be viewed through the [../common/README.md](../common/README.md).

## How to use this example

### Configure the project

```
idf.py menuconfig
```

### Build and Flash

Build the project and flash it to the board, then run monitor tool to view serial output.

```
idf.py -p PORT flash monitor
```

(To exit the serial monitor, type ``Ctrl-]``.)

## Example Output

The output when receiving metadata:

```
I (81700) RC_CT: AVRC event notification: 2
I (81740) RC_CT: AVRC metadata rsp: attribute id 0x1, 
I (81740) RC_CT: AVRC metadata rsp: attribute id 0x2, 
I (81740) RC_CT: AVRC metadata rsp: attribute id 0x4, 
I (81750) RC_CT: AVRC metadata rsp: attribute id 0x20,
```

After the Target reports its notification capabilities, the example also queries playback status and player application settings. Against the `a2dp_source` example, which advertises repeat mode, the responses look like this. `status 0x0` means the Target accepted the command:

```
I (81800) RC_CT: GetPlayStatus: length 600000 ms, position 0 ms, status 0x0
I (81810) RC_CT: InformDisplayCharset: status 0x0
I (81820) RC_CT: ListPlayerAppAttr: status 0x0, count 1
I (81820) RC_CT:   id 0x2
I (81830) RC_CT: ListPlayerAppValues: status 0x0, count 2
I (81830) RC_CT:   id 0x1
I (81830) RC_CT:   id 0x2
I (81840) RC_CT: GetCurPlayerAppValue: status 0x0, count 1
I (81840) RC_CT:   attr 2 = 1
I (81850) RC_CT: GetAppAttrText: status 0x0, id 2, charset 0x6a, text Repeat
I (81860) RC_CT: GetAppValueText: status 0x0, id 1, charset 0x6a, text Off
I (81860) RC_CT: GetAppValueText: status 0x0, id 2, charset 0x6a, text Single Track
I (81870) RC_CT: SetPlayerAppValue: status 0x0
```

`GetPlayStatus` position and status follow the Target's playback. `SetPlayerAppValue` is sent once, to set repeat mode to single track, and only when that value is in the list above.

## Troubleshooting

For any technical queries, please open an [issue](https://github.com/espressif/esp-idf/issues) on GitHub. We will get back to you soon.
