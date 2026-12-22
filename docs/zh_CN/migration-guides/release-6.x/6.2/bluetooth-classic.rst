经典蓝牙
========

:link_to_translation:`en:[English]`

Bluedroid
---------

    以下 Bluedroid API 已变更：

    - :component_file:`/bt/host/bluedroid/api/include/api/esp_hf_defs.h`

        - 类型 ``esp_hf_wbs_config_t`` 已替换为 ``esp_hf_codec_mode_t``，新的公开类型表示协商得到的编解码（CVSD， mSBC 或 LC3-SWB），而不再是“是否开启宽带语音”的开关。``esp_hf_wbs_config_t`` 保留为 ``esp_hf_codec_mode_t`` 的废弃别名。

        - 枚举名已重命名，数值 0 / 1 / 2 保持不变。旧的 ``ESP_HF_WBS_*`` 名称仍作为宏别名指向新枚举：

            .. list-table::
               :header-rows: 1
               :widths: 40 40 20

               * - 旧枚举
                 - 新枚举
                 - 取值
               * - ``ESP_HF_WBS_NONE``
                 - ``ESP_HF_CODEC_NONE``
                 - 0
               * - ``ESP_HF_WBS_NO``
                 - ``ESP_HF_CODEC_CVSD``
                 - 1
               * - ``ESP_HF_WBS_YES``
                 - ``ESP_HF_CODEC_MSBC``
                 - 2
               * - —
                 - ``ESP_HF_CODEC_LC3``
                 - 3

        - 现有对 ``ESP_HF_WBS_NO`` / ``ESP_HF_WBS_YES`` 的 ``switch`` 或比较仍可编译。新代码请使用新名称。

        - ``ESP_HF_CODEC_NONE`` 表示尚未协商编解码，或将偏好重置为协议栈默认值，并不表示不能使用 CVSD。``ESP_HF_CODEC_CVSD`` 表示当前选中的是窄带编解码，可能是对端不支持宽带、未开启宽带，或从 mSBC / LC3 回退。

        - ``ESP_HF_CODEC_LC3`` 为新增取值。若代码用编解码值去下标访问只有 3 项的表，需补充 LC3 项或增加 default 分支。

        - 不要把 ``esp_hf_codec_mode_t`` 当作能力位图。对端编解码能力通过 ``ESP_HF_BAC_RESPONSE_EVT`` 中的 ``ESP_HF_CODEC_CAP_CVSD`` / ``ESP_HF_CODEC_CAP_MSBC`` / ``ESP_HF_CODEC_CAP_LC3`` 单独上报。

        - 音频连接状态新增 ``ESP_HF_AUDIO_STATE_CONNECTED_LC3``，用于表示已建立的 LC3-SWB 链路，与现有的 ``ESP_HF_AUDIO_STATE_CONNECTED`` （CVSD）和 ``ESP_HF_AUDIO_STATE_CONNECTED_MSBC`` 并列。

        - ``ESP_HF_IND_TYPE_MAX`` 和 ``ESP_HF_AT_RESPONSE_CODE_MAX`` 追加在原有枚举之后，已有取值不变。对这两个枚举做 ``switch`` 且没有 ``default`` 分支时，打开 ``-Werror=switch`` 将无法编译。

    - :component_file:`/bt/host/bluedroid/api/include/api/esp_hf_ag_api.h`

        - ``esp_hf_ag_set_codec()`` 的参数类型改为 ``esp_hf_codec_mode_t``。传入 ``ESP_HF_CODEC_CVSD``、``ESP_HF_CODEC_MSBC``、``ESP_HF_CODEC_LC3``，或 ``ESP_HF_CODEC_NONE`` 以恢复协议栈默认偏好。

        - ``ESP_HF_WBS_RESPONSE_EVT`` （``wbs_rep``）：字段 ``codec`` 的类型改为 ``esp_hf_codec_mode_t``。字段名 ``codec`` 未改。新增 ``status`` 字段（``esp_bt_status_t``），用于报告请求是否成功。

        - ``ESP_HF_BCS_RESPONSE_EVT`` （``bcs_rep``）：字段 ``mode`` 的类型改为 ``esp_hf_codec_mode_t``。字段名 ``mode`` 未改。

        - ``esp_hf_ag_init()`` 已废弃，请改用 ``esp_hf_ag_init_with_cfg()``。旧函数仍会同时注册 HFP 和 HSP，与 ``ESP_HF_AG_INIT_CONFIG_DEFAULT()`` 相同。

        - 将 ``service_mask`` 设为 ``ESP_HF_AG_SERVICE_HSP`` 可只注册 HSP，设为 ``ESP_HF_AG_SERVICE_HFP`` 可只注册 HFP。掩码为 0 或包含未知位时返回 ``ESP_ERR_INVALID_ARG``。仅 HSP 的 AG 发布的是 Headset Audio Gateway（UUID ``0x1112``），对端必须是 HSP Headset。Bluedroid HF Client 和 ``hfp_hf`` 示例只查找 Hands-Free AG（UUID ``0x111F``），无法与之连接。

        - ``ESP_HF_CONNECTION_STATE_EVT`` （``conn_stat``）新增 ``peer_service``。RFCOMM 打开成功时为 ``ESP_HF_AG_SERVICE_HFP`` 或 ``ESP_HF_AG_SERVICE_HSP``，SLC 连接和断开时再次上报。打开失败时为 0。两边服务都注册时，出站连接可能从 HFP 回落到 HSP，不能用初始化掩码判断实际连上的服务。

        - 呼出、接听、拒接、挂断、音量控制以及音频连接和断开在 HSP 链路上仍然有效。处理这些呼叫时，协议栈仍可能提交指示器上报等仅 HFP 的结果。这些结果会被丢掉并打印 warning。振铃和 SCO 连接不受影响。

        - 以下接口仅 HFP 链路有效。HSP 链路上请求会被忽略，并打印 warning：``esp_hf_ag_ciev_report()``、``esp_hf_ag_cind_response()``、``esp_hf_ag_cops_response()``、``esp_hf_ag_clcc_response()``、``esp_hf_ag_cnum_response()``。``esp_hf_ag_set_codec()`` 同样仅 HFP 有效，HSP 上 ``ESP_HF_WBS_RESPONSE_EVT`` 会报告失败。``esp_hf_ag_vra_control()`` 在 HSP 链路或对端不支持语音识别时不会发送 ``+BVRA``，并打印 warning，但仍会按请求建立或断开音频连接。

        - ``esp_hf_ag_register_callback()`` 在 ``callback`` 为 NULL 时返回 ``ESP_ERR_INVALID_ARG``。原先返回 ``ESP_FAIL``。

        - ``esp_hf_ag_vra_control()`` 仅接受 ``ESP_HF_VR_STATE_ENABLED`` 和 ``ESP_HF_VR_STATE_DISABLED``，其他 ``value`` 返回 ``ESP_ERR_INVALID_ARG``。

        - ``esp_hf_ag_volume_control()`` 仅接受 ``ESP_HF_VOLUME_CONTROL_TARGET_SPK`` 和 ``ESP_HF_VOLUME_CONTROL_TARGET_MIC``，其他 ``type`` 返回 ``ESP_ERR_INVALID_ARG``。音量范围 0–15 未改。

        - ``esp_hf_ag_cmee_send()`` 在 ``response_code`` 超出 ``[ESP_HF_AT_RESPONSE_CODE_OK, ESP_HF_AT_RESPONSE_CODE_MAX)`` 时返回 ``ESP_ERR_INVALID_ARG``。``error_code`` 请传入已定义的 ``esp_hf_cme_err_t`` 取值，该枚举是稀疏的。

        - ``esp_hf_ag_unknown_at_send()`` 仍接受 NULL ``unat``，并发送默认的 ERROR 结果。

        - ``esp_hf_ag_ciev_report()`` 在 ``ind_type`` 小于 ``ESP_HF_IND_TYPE_CALL`` 或大于等于 ``ESP_HF_IND_TYPE_MAX`` 时返回 ``ESP_ERR_INVALID_ARG``。

        - ``esp_hf_ag_cind_response()`` 在通话、呼叫建立、网络、漫游或呼叫保持参数超出各自枚举时返回 ``ESP_ERR_INVALID_ARG``。信号强度和电池电量 0–5 的检查保持原样。

        - 除空回调以外，上述参数原先会被下发，调用返回 ``ESP_OK``。

    - :component_file:`/bt/host/bluedroid/api/include/api/esp_a2dp_api.h`

        - ``ESP_A2D_MEDIA_CTRL_ACK_EVT`` （``media_ctrl_stat``）新增 ``conn_hdl``，表示被确认的媒体控制命令所属的 A2DP 连接句柄。

        - 断开连接和媒体控制可以按连接句柄指定目标连接。句柄来自 ``ESP_A2D_CONNECTION_STATE_EVT`` 上报的 ``conn_hdl``。原先按地址、或不带连接参数的 API 仍然保留，并标记为废弃：

            .. list-table::
               :header-rows: 1
               :widths: 50 50

               * - 废弃 API
                 - 替代 API
               * - ``esp_a2d_sink_disconnect()``
                 - ``esp_a2d_sink_disconnect_by_handle()``
               * - ``esp_a2d_source_disconnect()``
                 - ``esp_a2d_source_disconnect_by_handle()``
               * - ``esp_a2d_media_ctrl()``
                 - ``esp_a2d_media_ctrl_by_handle()``

        - 与已连接的 A2DP 对端不匹配的句柄不会生效。媒体控制会以 ``ESP_A2D_MEDIA_CTRL_ACK_FAILURE`` 应答。断开请求会被忽略。

        - ``esp_a2d_register_callback()`` 在 ``callback`` 为 NULL 时返回 ``ESP_ERR_INVALID_ARG``。原先返回 ``ESP_FAIL``。

        - ``esp_a2d_sink_disconnect()`` 和 ``esp_a2d_source_disconnect()`` 在 ``remote_bda`` 为 NULL 时返回 ``ESP_ERR_INVALID_ARG``。原先返回 ``ESP_FAIL``。

        - ``esp_a2d_sink_connect()`` 和 ``esp_a2d_source_connect()`` 在 ``remote_bda`` 为 NULL 时返回 ``ESP_ERR_INVALID_ARG``。原先会把空地址传给 ``memcpy``。

        - ``esp_a2d_sink_set_active_device()`` 先检查协议栈状态，再检查 ``conn_hdl``。协议栈未启用或正在反初始化时，非法句柄返回 ``ESP_ERR_INVALID_STATE``。原先返回 ``ESP_ERR_INVALID_ARG``。

        - 使用内部编解码器时（未启用 ``CONFIG_BT_A2DP_USE_EXTERNAL_CODEC``），``esp_a2d_sink_register_stream_endpoint()`` 和 ``esp_a2d_source_register_stream_endpoint()`` 返回 ``ESP_ERR_NOT_SUPPORTED``。同一配置下，``esp_a2d_sink_register_audio_data_callback()`` 也返回 ``ESP_ERR_NOT_SUPPORTED``，因为协议栈不会上交编码帧。启用外部编解码器时，``esp_a2d_sink_register_data_callback()`` 和 ``esp_a2d_source_register_data_callback()`` 返回 ``ESP_ERR_NOT_SUPPORTED``，因为协议栈里没有 PCM 编解码。这些调用原先返回 ``ESP_OK``，且不会保存回调或端点。检查返回值的代码现在会看到 ``ESP_ERR_NOT_SUPPORTED``。

    - :component_file:`/bt/host/bluedroid/api/include/api/esp_avrc_api.h`

        - ``*_by_handle`` AVRCP Controller 发送接口的事务标签为 ``0`` 到 ``ESP_USER_AVRC_TRANS_LABEL_MAX`` （13）。``14`` 和 ``15`` 保留给协议栈（A2DP Sink 切换活动设备时的 Play/Pause）。向这些接口传入 14 或 15 会返回 ``ESP_ERR_INVALID_ARG``。已废弃的发送接口仍接受 ``0`` 到 ``ESP_AVRC_TRANS_LABEL_MAX`` （15）。

        - AVRCP CT 和 TG 回调中的 ``conn_hdl`` 现为 ``esp_avrc_conn_hdl_t``。无效值为 ``ESP_AVRC_INVALID_CONN_HDL``。原先类型为 ``esp_a2d_conn_hdl_t``，由同一对端的 A2DP 连接填充。AVRCP 先于 A2DP 建立时，``ESP_AVRC_CT_CONNECTION_STATE_EVT`` 中的 ``conn_hdl`` 常为 0。没有匹配的 A2DP 链路时，响应事件也会上报 0。

        - 句柄现为 ``ESP_AVRC_CT_CONNECTION_STATE_EVT`` 或 ``ESP_AVRC_TG_CONNECTION_STATE_EVT`` 上报的 ``conn_hdl``，不再依赖 A2DP。同一会话槽位（一般为 ``1`` 到 ``N``）断开后重连，数值不变。请与 ``remote_bda`` 一起使用：断开后另一对端可能复用同一槽位和同一句柄。

        - ``esp_avrc_ct_send_*_by_handle()`` 和 ``esp_avrc_tg_send_rn_rsp_by_handle()`` 使用该句柄。传入 ``ESP_AVRC_INVALID_CONN_HDL`` 返回 ``ESP_ERR_INVALID_ARG``。A2DP 的 ``conn_hdl`` 不是合法参数。不带句柄的废弃发送 API 行为不变，仍作用于当前活动 A2DP 对端的 AVRCP 会话；没有活动对端时作用于第一个已连接的 AVRCP 会话。只使用这些 API、且不读取 ``conn_hdl`` 的代码不必修改。

        - :example:`bluetooth/bluedroid/classic_bt/a2dp_source` 和 :example:`bluetooth/bluedroid/classic_bt/a2dp_source_aac` 将 AVRCP 句柄与 A2DP 句柄分开保存。

          .. code-block:: c

              // 修改前：把 A2DP 句柄传给 AVRCP。A2DP 连上之前该值常为 0。
              esp_avrc_ct_send_get_rn_capabilities_cmd_by_handle(s_a2d_conn_hdl, tl);

              // 修改后：保存 AVRCP 连接回调里的句柄。
              case ESP_AVRC_CT_CONNECTION_STATE_EVT:
                  s_avrc_conn_hdl = rc->conn_stat.connected ?
                      rc->conn_stat.conn_hdl : ESP_AVRC_INVALID_CONN_HDL;
                  if (rc->conn_stat.connected) {
                      esp_avrc_ct_send_get_rn_capabilities_cmd_by_handle(s_avrc_conn_hdl, tl);
                  }
                  break;

        - Cover Art 的连接、断开和取图使用同一个 AVRCP 句柄。原先不带连接参数的 API 仍然保留，并标记为废弃：

            .. list-table::
               :header-rows: 1
               :widths: 50 50

               * - 废弃 API
                 - 替代 API
               * - ``esp_avrc_ct_cover_art_connect()``
                 - ``esp_avrc_ct_cover_art_connect_by_handle()``
               * - ``esp_avrc_ct_cover_art_disconnect()``
                 - ``esp_avrc_ct_cover_art_disconnect_by_handle()``
               * - ``esp_avrc_ct_cover_art_get_image_properties()``
                 - ``esp_avrc_ct_cover_art_get_image_properties_by_handle()``
               * - ``esp_avrc_ct_cover_art_get_image()``
                 - ``esp_avrc_ct_cover_art_get_image_by_handle()``
               * - ``esp_avrc_ct_cover_art_get_linked_thumbnail()``
                 - ``esp_avrc_ct_cover_art_get_linked_thumbnail_by_handle()``

        - ``ESP_AVRC_CT_COVER_ART_STATE_EVT`` （``cover_art_state``）和 ``ESP_AVRC_CT_COVER_ART_DATA_EVT`` （``cover_art_data``）带有 ``remote_bda`` 和 ``conn_hdl`` （``esp_avrc_conn_hdl_t``），表示该 Cover Art 事件所属的对端。把这个 ``conn_hdl`` 传给 Cover Art 的 ``*_by_handle`` 接口。A2DP 句柄不是合法参数。
        - ``esp_avrc_tg_init()`` 已废弃，请改用 ``esp_avrc_tg_init_with_cfg()`` 和 ``esp_avrc_tg_cfg_t``，并在 A2DP 初始化前调用。从 ``ESP_AVRC_TG_CFG_DEFAULT()`` （``app_settings`` 为 false）开始，应用支持 Player Application Settings 时再把 ``app_settings`` 设为 true。废弃函数仍使用 ``ESP_AVRC_TG_CFG_DEFAULT()``，Player Application Settings 的 SDP 位保持关闭，这些命令会被立即拒绝。

        - GetPlayStatus 和 GetElementAttributes 始终分别上报为 ``ESP_AVRC_TG_GET_PLAY_STATUS_EVT`` 和 ``ESP_AVRC_TG_GET_ELEM_ATTR_EVT``。A2DP Source 的 Target SDP 记录声明 Category 1，AVRCP 要求 Category 1 Target 支持这两条命令。``ESP_AVRC_TG_INFORM_DISPLAY_CHARSET_EVT`` 也始终由协议栈接受。将 ``esp_avrc_tg_cfg_t::app_settings`` 设为 true 会在 AVRCP Target 的 SDP 记录中声明支持 Player Application Settings，并将 ``ESP_AVRC_TG_LIST_PLAYER_APP_ATTR_EVT`` 到 ``ESP_AVRC_TG_GET_PLAYER_APP_VALUE_TEXT_EVT`` 以及 ``ESP_AVRC_TG_SET_PLAYER_APP_VALUE_EVT`` 上报给应用。应用必须回复 GetPlayStatus 和 GetElementAttributes；大约 800 ms 内没有回复时，协议栈会以内部错误拒绝该命令。

        - 上述查询事件以及 ``ESP_AVRC_TG_SET_PLAYER_APP_VALUE_EVT`` 均携带 16 位事务 ID ``trans_id``。应用需要在 800 ms 内传入事件上报的 ``esp_avrc_conn_hdl_t`` 和 ``trans_id``，调用对应的 ``esp_avrc_tg_send_xxx_rsp()`` （``SetPlayerApplicationSettingValue`` 对应 ``esp_avrc_tg_send_set_app_value_rsp()``）回复，或调用 ``esp_avrc_tg_send_meta_reject()`` 拒绝。``ESP_AVRC_TG_SEND_META_RSP_EVT`` 会通知应用该回复已发出（``ESP_AVRC_TG_RSP_ACCEPTED``）还是被丢弃。如果应用在大约 800 ms 内没有回复，协议栈会以内部错误拒绝这条命令，上报 ``ESP_AVRC_TG_RSP_REJECTED_TIMEOUT`` 的 ``ESP_AVRC_TG_SEND_META_RSP_EVT``，并丢弃之后携带该 ``trans_id`` 的回复。

        - 如果包含较长文本或媒体属性的响应无法放入协议栈内部响应缓冲区，响应 API 会返回 ``ESP_ERR_INVALID_ARG``，请求仍保持挂起状态，可以缩短内容后重试。协议栈后续组包失败时，会先向 Controller 发送 ``INTERNAL_ERR`` 拒绝，再结束这条请求。

        - ``ESP_AVRC_TG_SET_PLAYER_APP_VALUE_EVT`` （``set_app_value``）：新增 ``trans_id``。``p_vals`` 指向的缓冲区仅在回调期间有效，如将事件分发到其他任务处理，需先对 ``p_vals`` 进行深拷贝。请校验请求的属性及取值均受本地播放器支持后调用 ``esp_avrc_tg_send_set_app_value_rsp()``，存在不支持项时调用 ``esp_avrc_tg_send_meta_reject(..., ESP_AVRC_META_STS_BAD_PARAM)``。

        - ``esp_avrc_tg_send_rn_rsp_by_handle()`` 现在支持 ``ESP_AVRC_RN_CAP_ALLOWED_EVT`` 中的所有事件，不再只支持 ``ESP_AVRC_RN_VOLUME_CHANGE``。``esp_avrc_rn_param_t`` 新增 ``sys_status`` 和 ``app_setting`` 成员。``app_setting`` 最多携带 ``ESP_AVRC_RN_APP_SETTING_MAX`` （8）个属性，联合体大小从 8 字节变为 20 字节。源码兼容，但依赖旧大小的预编译代码需要重新编译。

        - Controller 现在可以发送 Player Application Settings 的查询命令和 InformDisplayableCharacterSet。响应事件是 ``ESP_AVRC_CT_LIST_APP_ATTR_RSP_EVT`` 到 ``ESP_AVRC_CT_SET_PLAYER_APP_VALUE_RSP_EVT``。Controller 也可以注册 ``ESP_AVRC_RN_APP_SETTING_CHANGE``。没有调用这些 API 的应用保持原来的行为。

        - 新增的 Player Application Settings 响应事件都包含请求的事务标签 ``tl``。属性文本和取值文本响应会针对每个响应只上报一次，并通过 ``num`` 携带全部文本条目，应用可以据此区分并发请求并判断响应结束。每条文本最多保留 31 字节，需要截断时通过 ``truncated`` 标记；UTF-8 文本只会在码点边界截断。

    - :component_file:`/bt/host/bluedroid/api/include/api/esp_spp_api.h`

        - ``ESP_SPP_MODE_CB`` 下的 ``esp_spp_write()`` 会把整包数据拷进发送缓冲并立即返回。``ESP_OK`` 表示数据已入队，不是已经发出。``len`` 永远无法放入发送缓冲时返回 ``ESP_ERR_INVALID_SIZE``，这一包不会入队。对于 ``ESP_ERR_INVALID_SIZE``，等待 ``ESP_SPP_CONG_EVT`` 没有用，因为这块缓冲永远装不下。``len`` 能够放入但当前剩余空间不足时返回 ``ESP_ERR_NO_MEM``，这一包不会入队。只有在收到 ``cong`` 为 false 的 ``ESP_SPP_CONG_EVT`` 之后，才能重试这一包。``ESP_OK`` 之后不要再提交同一包数据：协议栈内部之后的失败会保留已入队的数据，不需要应用重发。

        - ``ESP_SPP_CONG_EVT`` 现在只表示发送缓冲解除拥塞。``cong`` 固定为 false。进入拥塞由 ``esp_spp_write()`` 返回 ``ESP_ERR_NO_MEM`` 表示。如果代码在等 ``cong == true``，或者把每一次 ``ESP_SPP_CONG_EVT`` 都当成停止发送的信号，需要改掉。

        - ``ESP_SPP_WRITE_EVT`` 表示一块不超过对端 MTU 的数据已经提交给 RFCOMM。``status`` 为 ``ESP_SPP_SUCCESS``。提交失败不会通过它上报。``write.cong`` 仍可用来决定是否发下一包。不要在这个事件里重发同一包数据。

        - ``esp_spp_cb_param_t.write.cong`` 现在表示发送缓冲拥塞，不再表示 RFCOMM 拥塞。收到 ``cong`` 为 false 的 ``ESP_SPP_WRITE_EVT`` 后再发下一包仍然可用，但不推荐。请优先使用 ``esp_spp_write()`` 的返回值和 ``ESP_SPP_CONG_EVT``。

        - ``esp_spp_cfg_t::tx_buffer_size`` 必须在 ``ESP_SPP_MIN_TX_BUFFER_SIZE`` （100）到 ``ESP_SPP_MAX_TX_BUFFER_SIZE`` （``ESP_SPP_MAX_MTU * 10``）之间。两种模式传入 ``0`` 时，``esp_spp_enhanced_init()`` 都会改用 ``ESP_SPP_DEFAULT_TX_BUFFER_SIZE`` 并打印警告。其他超出该范围的值返回 ``ESP_ERR_INVALID_ARG``。``BT_SPP_DEFAULT_CONFIG()`` 用于 VFS 模式，``BT_SPP_CB_MODE_DEFAULT_CONFIG()`` 用于回调模式，两者都使用 ``ESP_SPP_DEFAULT_TX_BUFFER_SIZE``，当前等于最大值。

        - 每个已建立的 SPP 连接都会在 Bluedroid 内部分配一块 ``tx_buffer_size`` 字节的发送缓冲。``ESP_SPP_DEFAULT_TX_BUFFER_SIZE`` 当前是 9900 字节。最多 8 路连接时，回调模式应用的可用内部 RAM 比修改前少，因为修改前没有这块缓冲。

        - ``ESP_SPP_MODE_VFS`` 的 ``write()`` 仍会阻塞到数据入队。VFS 应用不处理 ``ESP_SPP_CONG_EVT`` 和 ``ESP_SPP_WRITE_EVT``。``tx_buffer_size`` 为 ``0`` 时使用默认值，其他值必须在上述范围内。

        - :example:`bluetooth/bluedroid/classic_bt/bt_spp_initiator` 在 ``ESP_SPP_OPEN_EVT`` 中创建任务，循环调用 ``esp_spp_write()``。返回 ``ESP_ERR_NO_MEM`` 时任务阻塞，直到 ``cong == false`` 的 ``ESP_SPP_CONG_EVT``。``ESP_SPP_CLOSE_EVT`` 停止该任务，任务随后自行删除。

          .. code-block:: c

              // 修改前：下一次写入由 ESP_SPP_WRITE_EVT 触发，
              // ESP_SPP_CONG_EVT 同时表示进入拥塞和解除拥塞。
              case ESP_SPP_WRITE_EVT:
                  esp_spp_write(param->write.handle, len, data);
                  break;
              case ESP_SPP_CONG_EVT:
                  if (!param->cong.cong) {
                      esp_spp_write(param->cong.handle, len, data);
                  }
                  break;

              // 修改后：在应用任务里写入。ESP_OK 表示已入队。
              // ESP_ERR_NO_MEM 则等到解除拥塞后再重试这一包。
              esp_err_t err = esp_spp_write(handle, len, data);
              if (err == ESP_ERR_NO_MEM) {
                  // 阻塞到 cong == false 的 ESP_SPP_CONG_EVT
              }
              // ESP_SPP_WRITE_EVT 只表示一块数据已经提交给 RFCOMM。

    - :component_file:`/bt/host/bluedroid/api/include/api/esp_hf_client_api.h`

        - ``esp_hf_client_register_callback()`` 在 ``callback`` 为 NULL 时返回 ``ESP_ERR_INVALID_ARG``。原先返回 ``ESP_FAIL``。

        - ``esp_hf_client_volume_update()`` 仅接受 ``ESP_HF_VOLUME_CONTROL_TARGET_SPK`` 和 ``ESP_HF_VOLUME_CONTROL_TARGET_MIC``，其他 ``type`` 返回 ``ESP_ERR_INVALID_ARG``。音量范围 0–15 未改。

        - ``esp_hf_client_dial_memory()`` 在 ``location`` 小于 1 时返回 ``ESP_ERR_INVALID_ARG``。

        - ``esp_hf_client_send_chld_cmd()`` 在 ``chld`` 超出 ``ESP_HF_CHLD_TYPE_REL`` 到 ``ESP_HF_CHLD_TYPE_PRIV_X`` 时返回 ``ESP_ERR_INVALID_ARG``。``chld`` 为 ``ESP_HF_CHLD_TYPE_REL_X`` 或 ``ESP_HF_CHLD_TYPE_PRIV_X`` 且 ``idx`` 小于 1 时同样返回 ``ESP_ERR_INVALID_ARG``。

        - ``esp_hf_client_send_btrh_cmd()`` 在 ``btrh`` 超出 ``ESP_HF_BTRH_CMD_HOLD`` 到 ``ESP_HF_BTRH_CMD_REJECT`` 时返回 ``ESP_ERR_INVALID_ARG``。

        - 非法的音量目标、记忆拨号位置、CHLD 命令或 BTRH 命令原先会返回 ``ESP_OK``，随后在协议栈内被丢弃。

    - :component_file:`/bt/host/bluedroid/api/include/api/esp_l2cap_bt_api.h`

        - ``esp_bt_l2cap_register_callback()`` 在 ``callback`` 为 NULL 时返回 ``ESP_ERR_INVALID_ARG``。原先返回 ``ESP_FAIL``。

        - ``esp_bt_l2cap_connect()`` 和 ``esp_bt_l2cap_start_srv()`` 在 ``(psm & 0x0101) != 0x0001`` 时返回 ``ESP_ERR_INVALID_ARG`` （PSM 为偶数，或 bit 8 为 1）。``esp_bt_l2cap_connect()`` 在对端地址为 NULL 时仍返回 ``ESP_ERR_INVALID_ARG``。``esp_bt_l2cap_stop_srv()`` 仍会下发 PSM，``0`` 仍表示停止全部 server，与 ``esp_bt_l2cap_stop_all_srv()`` 相同。connect 和 start 上的非法 PSM 原先会被下发，调用返回 ``ESP_OK``。

    - :component_file:`/bt/host/bluedroid/api/include/api/esp_spp_api.h`

        - ``esp_spp_connect()`` 在 ``remote_scn`` 为 0 或大于等于 ``ESP_SPP_MAX_SCN`` （31），或 ``role`` 既不是 ``ESP_SPP_ROLE_MASTER`` 也不是 ``ESP_SPP_ROLE_SLAVE`` 时返回 ``ESP_ERR_INVALID_ARG``。对端地址为 NULL 的检查保持原样。

        - ``esp_spp_start_srv()`` 和 ``esp_spp_start_srv_with_cfg()`` 在 ``local_scn`` 大于等于 ``ESP_SPP_MAX_SCN``，或 ``role`` 既不是 master 也不是 slave 时返回 ``ESP_ERR_INVALID_ARG``。``local_scn`` 为 0 时仍由协议栈分配服务通道。这些取值原先会被下发，调用返回 ``ESP_OK``。

    - :component_file:`/bt/host/bluedroid/api/include/api/esp_sdp_api.h`

        - ``esp_sdp_register_callback()`` 在 ``callback`` 为 NULL 时返回 ``ESP_ERR_INVALID_ARG``。原先返回 ``ESP_FAIL``。

        - ``esp_sdp_search_record()`` 在 ``bd_addr`` 为 NULL，或 ``uuid.len`` 不是 ``ESP_UUID_LEN_16``、``ESP_UUID_LEN_32``、``ESP_UUID_LEN_128`` 时返回 ``ESP_ERR_INVALID_ARG``。空地址原先会在 ``memcpy`` 中出错。不支持的长度原先会被下发，调用返回 ``ESP_OK``。

    - :component_file:`/bt/host/bluedroid/api/include/api/esp_pbac_api.h`

        - ``esp_pbac_register_callback()`` 在 ``callback`` 为 NULL 时返回 ``ESP_ERR_INVALID_ARG``。原先返回 ``ESP_FAIL``。

    - :component_file:`/bt/host/bluedroid/api/include/api/esp_gap_bt_api.h`

        - ``esp_bt_gap_read_rssi_delta()`` 和 ``esp_bt_gap_read_acl_real_rssi()`` 在 ``remote_addr`` 为 NULL 时返回 ``ESP_ERR_INVALID_ARG``。空地址原先会传给 ``memcpy``。

        - ``esp_bt_gap_get_profile_status()`` 先检查协议栈状态，再检查 ``profile_status``。协议栈未启用且 ``profile_status`` 为 NULL 时返回 ``ESP_ERR_INVALID_STATE``。原先返回 ``ESP_ERR_INVALID_ARG``。

    - :component_file:`/bt/host/bluedroid/api/include/api/esp_bt_device.h`

        - 新增 ``ESP_BT_DEV_COEX_TYPE_MAX``。``ESP_BT_DEV_COEX_TYPE_BLE`` 和 ``ESP_BT_DEV_COEX_TYPE_BT`` 的取值不变。没有 ``default`` 分支的 ``switch`` 需要按上面 HFP 新增枚举同样处理。

        - ``esp_bt_dev_coex_status_config()`` 在 ``type`` 小于 ``ESP_BT_DEV_COEX_TYPE_BLE`` 或大于等于 ``ESP_BT_DEV_COEX_TYPE_MAX`` 时返回 ``ESP_ERR_INVALID_ARG``。这些取值原先会被下发。

        - ``esp_bt_config_file_path_get()`` 和 ``esp_bt_config_file_path_update()`` 在 ``file_path`` 为 NULL 时返回 ``ESP_ERR_INVALID_ARG``。原先返回 ``ESP_FAIL``。路径长度不小于 ``NVS_NS_NAME_MAX_SIZE`` 时，``esp_bt_config_file_path_update()`` 仍返回 ``ESP_FAIL``。

    - :component_file:`/bt/host/bluedroid/api/include/api/esp_pan_api.h`

        - ``ESP_PAN_OPENING_EVT`` 以及 ``esp_pan_cb_param_t`` 的 ``opening`` 成员已移除。``case ESP_PAN_OPENING_EVT:`` 不再能通过编译，请删除该分支。原先从 ``param->opening`` 读取的对端地址和连接句柄，改从 ``ESP_PAN_OPEN_EVT`` 的 ``param->open.remote_bda`` 和 ``param->open.handle`` 获取。

        - 在 ESP-IDF v6.2 中，``ESP_PAN_OPENING_EVT`` 的值为 3，``ESP_PAN_OPEN_EVT`` 为 4。移除后 ``ESP_PAN_OPEN_EVT`` 变为 3，其后每个枚举值都减 1。按数值 3 做 ``switch`` 的代码现在会进入 ``ESP_PAN_OPEN_EVT``。请改用枚举名，不要依赖数值。``ESP_PAN_CLOSE_EVT`` 及其后的事件同样前移。

        - 不再单独上报“连接正在建立”。连接未能建立时，只通过 ``status`` 为 ``ESP_PAN_FAILURE`` 的 ``ESP_PAN_OPEN_EVT`` 上报。连接建立完成时，仍通过 ``status`` 为 ``ESP_PAN_SUCCESS`` 的 ``ESP_PAN_OPEN_EVT`` 上报。

    函数签名未改。原先合法的参数在请求成功下发时仍返回 ``ESP_OK``。只判断返回值是否等于 ``ESP_OK`` 的代码无需修改，但上面改为返回 ``ESP_ERR_NOT_SUPPORTED`` 的 A2DP 注册调用除外。把空指针失败当成 ``ESP_FAIL`` 来比较的代码需要同时接受 ``ESP_ERR_INVALID_ARG``。

    建议替换：

    .. code-block:: c

        // 修改前
        esp_hf_ag_set_codec(bda, ESP_HF_WBS_YES);
        if (param->bcs_rep.mode == ESP_HF_WBS_NO) { /* CVSD */ }

        // 修改后
        esp_hf_ag_set_codec(bda, ESP_HF_CODEC_MSBC);
        if (param->bcs_rep.mode == ESP_HF_CODEC_CVSD) { /* CVSD */ }
        else if (param->bcs_rep.mode == ESP_HF_CODEC_LC3) { /* LC3-SWB */ }

        // 修改前
        esp_hf_ag_init();

        // 修改后：同时注册两个服务，与废弃函数相同
        esp_hf_ag_cfg_t cfg = ESP_HF_AG_INIT_CONFIG_DEFAULT();
        esp_hf_ag_init_with_cfg(&cfg);

        // 修改后：仅 HSP
        cfg.service_mask = ESP_HF_AG_SERVICE_HSP;
        esp_hf_ag_init_with_cfg(&cfg);
