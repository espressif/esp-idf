Bluetooth Classic
=================

:link_to_translation:`zh_CN:[中文]`

Bluedroid
---------

    The following Bluedroid API have been changed:

    - :component_file:`/bt/host/bluedroid/api/include/api/esp_a2dp_api.h`

        - ``esp_a2d_sink_register_stream_endpoint()`` and ``esp_a2d_source_register_stream_endpoint()`` return ``ESP_ERR_NOT_SUPPORTED`` when ``CONFIG_BT_A2DP_USE_EXTERNAL_CODEC`` is disabled, because the stream endpoints then come from the internal SBC codec. ``esp_a2d_sink_register_audio_data_callback()`` returns ``ESP_ERR_NOT_SUPPORTED`` in the same configuration. When the external codec is enabled, ``esp_a2d_sink_register_data_callback()`` and ``esp_a2d_source_register_data_callback()`` return ``ESP_ERR_NOT_SUPPORTED``.
