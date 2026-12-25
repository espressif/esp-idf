经典蓝牙
=================

:link_to_translation:`en:[English]`

Bluedroid
---------

    以下 Bluedroid API 发生变更

    - :component_file:`/bt/host/bluedroid/api/include/api/esp_a2dp_api.h`

        - 未启用 ``CONFIG_BT_A2DP_USE_EXTERNAL_CODEC`` 时，``esp_a2d_sink_register_stream_endpoint()`` 和 ``esp_a2d_source_register_stream_endpoint()`` 返回 ``ESP_ERR_NOT_SUPPORTED``，此时流端点由内部 SBC 编解码器提供。同一配置下，``esp_a2d_sink_register_audio_data_callback()`` 也返回 ``ESP_ERR_NOT_SUPPORTED``。启用外部编解码器时，``esp_a2d_sink_register_data_callback()`` 和 ``esp_a2d_source_register_data_callback()`` 返回 ``ESP_ERR_NOT_SUPPORTED``。
