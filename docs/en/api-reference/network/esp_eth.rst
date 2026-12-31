Ethernet
========

{IDF_TARGET_SOC_DMA_DESC_SIZE:default="", esp32="32 bytes", esp32p4=" 32 bytes (64 bytes in fact due to the need for proper memory alignment)", esp32s31="32 bytes"}
{IDF_TARGET_SOC_REF_CLK_IN_GPIO:default="", esp32="GPIO0", esp32p4="GPIO32, GPIO44 or GPIO50", esp32s31="GPIO13"}
{IDF_TARGET_SOC_REF_CLK_OUT_GPIO:default="", esp32="GPIO0, GPIO16 or GPIO17", esp32p4="", esp32s31="GPIO13"}
{IDF_TARGET_SOC_INTERNAL_CLK_OUT_SRC:default="", esp32s31="MPLL, CPLL or APLL"}
{IDF_TARGET_SOC_RMII_TX_EN:default="", esp32="GPIO21", esp32p4="GPIO33, GPIO40 or GPIO49", esp32s31="GPIO12"}
{IDF_TARGET_SOC_RMII_TXD0:default="", esp32="GPIO19", esp32p4="GPIO34 or GPIO41", esp32s31="GPIO8"}
{IDF_TARGET_SOC_RMII_TXD1:default="", esp32="GPIO22", esp32p4="GPIO35 or GPIO42", esp32s31="GPIO9"}
{IDF_TARGET_SOC_RMII_CRS_DV:default="", esp32="GPIO27", esp32p4="GPIO28, GPIO45 or GPIO51", esp32s31="GPIO15"}
{IDF_TARGET_SOC_RMII_RXD0:default="", esp32="GPIO25", esp32p4="GPIO29, GPIO46 or GPIO52", esp32s31="GPIO19"}
{IDF_TARGET_SOC_RMII_RXD1:default="", esp32="GPIO26", esp32p4="GPIO30, GPIO47 or GPIO53", esp32s31="GPIO18"}
{IDF_TARGET_SOC_RGMII_TX_CLK:default="", esp32s31="GPIO13"}
{IDF_TARGET_SOC_RGMII_TX_CTL:default="", esp32s31="GPIO12"}
{IDF_TARGET_SOC_RGMII_TXD0:default="", esp32s31="GPIO8"}
{IDF_TARGET_SOC_RGMII_TXD1:default="", esp32s31="GPIO9"}
{IDF_TARGET_SOC_RGMII_TXD2:default="", esp32s31="GPIO10"}
{IDF_TARGET_SOC_RGMII_TXD3:default="", esp32s31="GPIO11"}
{IDF_TARGET_SOC_RGMII_RX_CLK:default="", esp32s31="GPIO14"}
{IDF_TARGET_SOC_RGMII_RX_CTL:default="", esp32s31="GPIO15"}
{IDF_TARGET_SOC_RGMII_RXD0:default="", esp32s31="GPIO19"}
{IDF_TARGET_SOC_RGMII_RXD1:default="", esp32s31="GPIO18"}
{IDF_TARGET_SOC_RGMII_RXD2:default="", esp32s31="GPIO17"}
{IDF_TARGET_SOC_RGMII_RXD3:default="", esp32s31="GPIO16"}
{IDF_TARGET_SOC_PHY_REF_CLK_GPIO:default="", esp32p4="GPIO23 or GPIO39", esp32s31="GPIO35"}
{IDF_TARGET_SOC_PHY_REF_CLK_SRC:default="", esp32p4="MPLL", esp32s31="CPLL or MPLL"}
{IDF_TARGET_SOC_CNNT_GPIO_RANGE:default="", esp32s31="GPIO13 to GPIO19"}


:link_to_translation:`zh_CN:[中文]`

.. -------------------------------- Overview -----------------------------------

Overview
--------

.. only:: SOC_EMAC_SUPPORTED

    ESP-IDF provides a set of consistent and flexible APIs to support both internal Ethernet MAC (EMAC) controller and external SPI-Ethernet modules.

.. only:: not SOC_EMAC_SUPPORTED

    ESP-IDF provides a set of consistent and flexible APIs to support external SPI-Ethernet modules.

This programming guide is split into the following sections:

    1. :ref:`basic-ethernet-concepts`
    2. :ref:`driver-configuration-and-installation`
    3. :ref:`connect-driver-to-stack`
    4. :ref:`misc-operation-of-driver`

.. --------------------------- Basic Ethernet Concepts ------------------------------

.. _basic-ethernet-concepts:

Basic Ethernet Concepts
-----------------------

Ethernet is an asynchronous Carrier Sense Multiple Access with Collision Detect (CSMA/CD) protocol/interface. It is generally not well suited for low-power applications. However, with ubiquitous deployment, internet connectivity, high data rates, and limitless-range expandability, Ethernet can accommodate nearly all wired communications.

Normal IEEE 802.3 compliant Ethernet frames are between 64 and 1518 bytes in length. They are made up of five or six different fields: a destination MAC address (DA), a source MAC address (SA), a type/length field, a data payload, an optional padding field and a Cyclic Redundancy Check (CRC). Additionally, when transmitted on the Ethernet medium, a 7-byte preamble field and Start-of-Frame (SOF) delimiter byte are appended to the beginning of the Ethernet packet.

Thus the traffic on the twist-pair cabling appears as shown below:

.. rackdiag:: ../../../_static/diagrams/ethernet/data_frame_format.diag
    :caption: Ethernet Data Frame Format
    :align: center

Preamble and Start-of-Frame Delimiter
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

The preamble contains seven bytes of ``55H``. It allows the receiver to lock onto the stream of data before the actual frame arrives.

The Start-of-Frame Delimiter (SFD) is a binary sequence ``10101011`` (as seen on the physical medium). It is sometimes considered to be part of the preamble.

When transmitting and receiving data, the preamble and SFD bytes will be automatically generated or stripped from the packets.

Destination Address
^^^^^^^^^^^^^^^^^^^

The destination address field contains a 6-byte length MAC address of the device that the packet is directed to. If the Least Significant bit in the first byte of the MAC address is set, the address is a multicast destination. For example, 01-00-00-00-F0-00 and 33-45-67-89-AB-CD are multi-cast addresses, while 00-00-00-00-F0-00 and 32-45-67-89-AB-CD are not.

Packets with multi-cast destination addresses are designed to arrive and be important to a selected group of Ethernet nodes. If the destination address field is the reserved multicast address, i.e., FF-FF-FF-FF-FF-FF, the packet is a broadcast packet and it will be directed to everyone sharing the network. If the Least Significant bit in the first byte of the MAC address is clear, the address is a unicast address and will be designed for usage by only the addressed node.

Normally the EMAC controller incorporates receive filters which can be used to discard or accept packets with multi-cast, broadcast and/or unicast destination addresses. When transmitting packets, the host controller is responsible for writing the desired destination address into the transmit buffer.

Source Address
^^^^^^^^^^^^^^

The source address field contains a 6-byte length MAC address of the node which created the Ethernet packet. Users of Ethernet must generate a unique MAC address for each controller used. MAC addresses consist of two portions. The first three bytes are known as the Organizationally Unique Identifier (OUI). OUIs are distributed by the IEEE. The last three bytes are address bytes at the discretion of the company that purchased the OUI. For more information about MAC Address used in ESP-IDF, please see :ref:`MAC Address Allocation <MAC-Address-Allocation>`.

When transmitting packets, the assigned source MAC address must be written into the transmit buffer by the host controller.

Type/Length
^^^^^^^^^^^^^

The type/length field is a 2-byte field. If the value in this field is <= 1500 (decimal), it is considered a length field and it specifies the amount of non-padding data which follows in the data field. If the value is >= 1536, it represents the protocol the following packet data belongs to. The following are the most common type values:

  * IPv4 = 0800H
  * IPv6 = 86DDH
  * ARP = 0806H

Users implementing proprietary networks may choose to treat this field as a length field, while applications implementing protocols such as the Internet Protocol (IP) or Address Resolution Protocol (ARP), should program this field with the appropriate type defined by the protocol's specification when transmitting packets.

Payload
^^^^^^^

The payload field is a variable length field, anywhere from 0 to 1500 bytes. Larger data packets violates Ethernet standards and will be dropped by most Ethernet nodes.

This field contains the client data, such as an IP datagram.

Padding and FCS
^^^^^^^^^^^^^^^

The padding field is a variable length field added to meet the IEEE 802.3 specification requirements when small data payloads are used.

The DA, SA, type, payload, and padding of an Ethernet packet must be no smaller than 60 bytes in total. If the required 4-byte FCS field is added, packets must be no smaller than 64 bytes. If the payload field is less than 46-byte long, a padding field is required.

The FCS field is a 4-byte field that contains an industry-standard 32-bit CRC calculated with the data from the DA, SA, type, payload, and padding fields. Given the complexity of calculating a CRC, the hardware normally automatically generates a valid CRC and transmit it. Otherwise, the host controller must generate the CRC and place it in the transmit buffer.

Normally, the host controller does not need to concern itself with padding and the CRC which the hardware EMAC will also be able to automatically generate when transmitting and verify when receiving. However, the padding and CRC fields will be written into the receive buffer when packets arrive, so they may be evaluated by the host controller if needed.

.. note::
    Besides the basic data frame described above, Ethernet defines other frame types, including control frames and VLAN-tagged frames. ESP-IDF can process VLAN-tagged frames using the :ref:`Ethernet sublayer <ethernet-sublayer>`.

.. ------------------------------ Driver Operation --------------------------------

.. _driver-configuration-and-installation:

Configure MAC and PHY
---------------------

The Ethernet driver is composed of two parts: MAC and PHY.

.. only:: SOC_EMAC_SUPPORTED

    The communication between MAC and PHY can have diverse choices: **MII** (Media Independent Interface), **RMII** (Reduced Media Independent Interface), etc.

    .. figure:: ../../../_static/rmii-interface.png
        :scale: 80 %
        :alt: Ethernet RMII Interface
        :figclass: align-center

        Ethernet RMII Interface

    One of the obvious differences between MII and RMII is signal consumption. MII usually costs up to 18 signals, while the RMII interface can reduce the consumption to 9.

    .. only:: not SOC_EMAC_SUPPORT_1000M

        .. note::
            ESP-IDF only supports the RMII interface. Therefore, always set :cpp:member:`eth_esp32_emac_config_t::interface` to :cpp:enumerator:`eth_data_interface_t::EMAC_DATA_INTERFACE_RMII`.

    .. only:: SOC_EMAC_SUPPORT_1000M

        {IDF_TARGET_NAME} additionally supports **RGMII** (Reduced Gigabit Media Independent Interface), which is required to operate at 1000 Mbps. Set :cpp:member:`eth_esp32_emac_config_t::interface` to :cpp:enumerator:`eth_data_interface_t::EMAC_DATA_INTERFACE_RMII` or :cpp:enumerator:`eth_data_interface_t::EMAC_DATA_INTERFACE_RGMII` based on your board design. See :ref:`rgmii-interface` for the RGMII specific configuration.

        .. note::
            The MII interface is not supported by ESP-IDF.

    .. only:: esp32s31

        .. note::
            {IDF_TARGET_SOC_CNNT_GPIO_RANGE} belong to the CNNT power domain and require group-wide IO MUX handling. If any GPIO in this range is selected for an RMII or RGMII signal, all GPIOs in the range are routed to EMAC, including those not explicitly selected. Therefore, do not assign the remaining GPIOs in this range to non-EMAC functions.

    .. _rmii-interface:

    RMII Interface
    ^^^^^^^^^^^^^^^

    In RMII mode, both the receiver and transmitter signals are referenced to the ``REF_CLK``. ``REF_CLK`` **must be stable during any access to PHY and MAC**. Generally, there are three ways to generate the ``REF_CLK`` depending on the PHY device in your design:

    * Some PHY chips can derive the ``REF_CLK`` from its externally connected 25 MHz crystal oscillator (as seen the option **a** in the picture). In this case, you should configure :cpp:member:`eth_mac_clock_config_t::clock_mode` of :cpp:member:`eth_esp32_emac_config_t::clock_config` to :cpp:enumerator:`emac_rmii_clock_mode_t::EMAC_CLK_EXT_IN`.

    * Some PHY chip uses an externally connected 50 MHz crystal oscillator or other clock sources, which can also be used as the ``REF_CLK`` for the MAC side (as seen the option **b** in the picture). In this case, you still need to configure :cpp:member:`eth_mac_clock_config_t::clock_mode` of :cpp:member:`eth_esp32_emac_config_t::clock_config` to :cpp:enumerator:`emac_rmii_clock_mode_t::EMAC_CLK_EXT_IN`.

    * Some EMAC controllers can generate the ``REF_CLK`` using an internal high-precision PLL (as seen the option **c** in the picture). In this case, you should configure :cpp:member:`eth_mac_clock_config_t::clock_mode` of :cpp:member:`eth_esp32_emac_config_t::clock_config` to :cpp:enumerator:`emac_rmii_clock_mode_t::EMAC_CLK_OUT`.

    .. only:: esp32

        .. warning::
            If the RMII clock mode is configured to :cpp:enumerator:`emac_rmii_clock_mode_t::EMAC_CLK_OUT`, internal Audio PLL clock is used as a source of 50 MHz clock. Hence be sure it is not in collision with I2S bus configuration.

            When internal clock is selected, then ``GPIO0`` can be used to output the ``REF_CLK`` signal. However, the clock is outputted directly to the GPIO in this particular case and so it does not have direct relationship with EMAC peripheral. Sometimes this configuration may not work well with your PHY chip. If you are not using PSRAM in your design, GPIO16 or GPIO17 are also available to output the reference clock signal. The source of clock is the same (APLL) but these signals are routed from EMAC peripheral.

            If the RMII clock mode is configured to :cpp:enumerator:`emac_rmii_clock_mode_t::EMAC_CLK_EXT_IN`, then ``GPIO0`` is the only choice to input the ``REF_CLK`` signal. Please note that ``GPIO0`` is also an important strapping GPIO on ESP32. If GPIO0 samples a low level during power-up, ESP32 will go into download mode. The system will get halted until a manually reset. The workaround for this issue is disabling the ``REF_CLK`` in hardware by default so that the strapping pin is not interfered by other signals in the boot stage. Then, re-enable the ``REF_CLK`` in the Ethernet driver installation stage.

            The ways to disable the ``REF_CLK`` signal can be:

            * Disable or power down the crystal oscillator (as the case **b** in the picture).

            * Force the PHY device to reset status (as the case **a** in the picture). **This could fail for some PHY device** (i.e., it still outputs signals to GPIO0 even in reset state).

            Do not enable :cpp:member:`eth_phy_config_t::hold_reset_gpio` on ESP32 when PHY ``REF_CLK`` is connected to ``GPIO0``. Pad hold survives a CPU reset (including a Guru Meditation reboot), so the PHY stays out of reset and keeps clocking ``GPIO0`` during the next boot.

        .. warning::

            If you want the **Ethernet to work with Wi-Fi or Bluetooth**, don’t select ESP32 as source of ``REF_CLK`` as it would result in ``REF_CLK`` instability. Either disable Wi-Fi or use a PHY or an external oscillator as the ``REF_CLK`` source.

    .. only:: not esp32

        .. note::
            If the RMII clock mode is configured to :cpp:enumerator:`emac_rmii_clock_mode_t::EMAC_CLK_OUT`, {IDF_TARGET_SOC_PHY_REF_CLK_GPIO} can be selected as output pin of the ``REF_CLK`` signal via IO_MUX. The clock is derived from a PLL ({IDF_TARGET_SOC_PHY_REF_CLK_SRC}) which is not directly associated with EMAC.

            If the RMII clock mode is configured to :cpp:enumerator:`emac_rmii_clock_mode_t::EMAC_CLK_EXT_IN`, {IDF_TARGET_SOC_REF_CLK_IN_GPIO} can be selected as input pin for the ``REF_CLK`` signal via IO_MUX.

            .. only:: SOC_EMAC_SUPPORT_1000M

                As an alternative on devices supporting 1000 Mbps operation, {IDF_TARGET_SOC_REF_CLK_OUT_GPIO} can be selected as output pin of the ``REF_CLK`` signal via IO_MUX. The clock is then derived from a PLL ({IDF_TARGET_SOC_INTERNAL_CLK_OUT_SRC}) which is directly associated with EMAC and so the ``REF_CLK`` is available to the EMAC internally (no need for external loopback). While this internal clock path is needed to generate the link-speed-dependent RGMII ``TX_CLK``, it is also available here in RMII mode.

    .. only:: not SOC_EMAC_RMII_CLK_OUT_INTERNAL_LOOPBACK

        .. warning::
            If the RMII clock mode is configured to :cpp:enumerator:`emac_rmii_clock_mode_t::EMAC_CLK_OUT` and {IDF_TARGET_SOC_PHY_REF_CLK_GPIO} is selected, the ``REF_CLK`` output signal must be looped back to the EMAC externally. You have to configure :cpp:member:`eth_mac_clock_config_t::clock_mode` of :cpp:member:`eth_esp32_emac_config_t::clock_config_out_in` to :cpp:enumerator:`emac_rmii_clock_mode_t::EMAC_CLK_EXT_IN` and select GPIO number associated with ``REF_CLK`` input GPIO's ({IDF_TARGET_SOC_REF_CLK_IN_GPIO}).


            .. figure:: ../../../_static/rmii_ref_clk.png
                :scale: 95 %
                :alt: RMII REF_CLK Output Loopback
                :figclass: align-center

                RMII REF_CLK Output Loopback

    .. only:: not esp32

        .. warning::
            If the RMII clock mode is configured to :cpp:enumerator:`emac_rmii_clock_mode_t::EMAC_CLK_OUT`, the EMAC derives the 50 MHz RMII reference clock from an internal PLL clock source via an integer divider. This PLL clock source can be shared with other peripherals, whose configuration can constrain its frequency. The available clock sources and sharing arrangements vary by chip target.

            If a shared PLL is fixed to a frequency that cannot be divided to 50 MHz within the required ±50 ppm tolerance, EMAC initialization will fail. For example, a PSRAM configuration can fix a shared MPLL to 320 MHz; no integer divisor of 320 MHz can produce 50 MHz within the required tolerance (the closest candidate is 320 / 6 ≈ 53.33 MHz).

            In this case, configure the peripheral sharing the PLL to use a compatible clock frequency, if possible. Otherwise, provide the ``REF_CLK`` from an external source (PHY or oscillator) and configure :cpp:enumerator:`emac_rmii_clock_mode_t::EMAC_CLK_EXT_IN` instead.

    **No matter which RMII clock mode you select, you really need to take care of the signal integrity of REF_CLK in your hardware design!** Keep the trace as short as possible. Keep it away from RF devices and inductor elements.

    .. only:: not SOC_EMAC_USE_MULTI_IO_MUX

        .. note::
            Signals used in the data plane are fixed to specific GPIOs via IO_MUX, they can not be modified to other GPIOs. Signals used in the control plane can be routed to any free GPIOs via Matrix. Please refer to `ESP32-Ethernet-Kit <https://docs.espressif.com/projects/esp-dev-kits/en/latest/esp32/esp32-ethernet-kit/index.html>`_ for hardware design example.

    .. only:: SOC_EMAC_USE_MULTI_IO_MUX

        Signals used in the data plane can be configured to predefined set of GPIOs via IO_MUX for the RMII, see below table. The data plane GPIO configuration is performed by the driver based on content of :cpp:member:`eth_esp32_emac_config_t::emac_dataif_gpio`. Signals used in the control plane can be routed to any free GPIOs via GPIO Matrix.

        .. list-table:: {IDF_TARGET_NAME} RMII Data Plane GPIO
            :header-rows: 1
            :widths: 50 50
            :align: center

            * - Pin Name
              - GPIO Number

            * - TX_EN
              - {IDF_TARGET_SOC_RMII_TX_EN}

            * - TXD0
              - {IDF_TARGET_SOC_RMII_TXD0}

            * - TXD1
              - {IDF_TARGET_SOC_RMII_TXD1}

            * - CRS_DV
              - {IDF_TARGET_SOC_RMII_CRS_DV}

            * - RXD0
              - {IDF_TARGET_SOC_RMII_RXD0}

            * - RXD1
              - {IDF_TARGET_SOC_RMII_RXD1}

    .. only:: SOC_EMAC_SUPPORT_1000M

        .. _rgmii-interface:

        RGMII Interface
        ^^^^^^^^^^^^^^^

        At 1000 Mbps, RGMII uses a four-bit-wide data path clocked at 125 MHz in both directions with data transferred on both clock edges. At 100 Mbps and 10 Mbps, the clocks run at 25 MHz and 2.5 MHz, respectively. Compared to RMII, RGMII adds ``TXD2``, ``TXD3``, ``RXD2`` and ``RXD3``, and replaces ``TX_EN``/``CRS_DV`` with ``TX_CTL``/``RX_CTL``.

        Unlike RMII, the two clocks are not shared:

        * ``RX_CLK`` is always sourced by the PHY and is an input to the {IDF_TARGET_NAME} EMAC. Configure the GPIO it is connected to in :cpp:member:`eth_mac_clock_config_t::clock_rx_gpio` of :cpp:member:`eth_esp32_emac_config_t::clock_config`.

        * ``TX_CLK`` is generated internally by the EMAC and output to the PHY. Configure the GPIO in :cpp:member:`eth_mac_clock_config_t::clock_tx_gpio`. The driver derives it from a PLL ({IDF_TARGET_SOC_INTERNAL_CLK_OUT_SRC}) and re-configures the divider whenever the link speed changes, so that it outputs 125 MHz at 1000 Mbps, 25 MHz at 100 Mbps and 2.5 MHz at 10 Mbps. The PLL used as its source is selected by :menuitem:`CONFIG_ETH_EMAC_INTERNAL_OUT_CLK_SRC` and defaults to letting the driver choose.

        Optionally, the EMAC can also output a 50 MHz ``PHY_REF_CLK`` so that the PHY does not need its own crystal. Set :cpp:member:`eth_mac_clock_config_t::clock_phy_ref_gpio` to the GPIO number {IDF_TARGET_SOC_PHY_REF_CLK_GPIO} to enable it, or to ``-1`` to leave it disabled. Its PLL source ({IDF_TARGET_SOC_PHY_REF_CLK_SRC}) is selected by :menuitem:`CONFIG_ETH_EMAC_PHY_REF_CLK_SRC`.

        The RGMII data plane and clock signals can be assigned to the following GPIOs via IO_MUX. Configure the data and control signals through :cpp:member:`eth_esp32_emac_config_t::emac_dataif_gpio`, and configure ``TX_CLK``, ``RX_CLK`` and ``PHY_REF_CLK`` through :cpp:member:`eth_esp32_emac_config_t::clock_config` as described above.

        .. list-table:: {IDF_TARGET_NAME} RGMII Data Plane and Clock GPIO
            :header-rows: 1
            :widths: 50 50
            :align: center

            * - Pin Name
              - GPIO Number

            * - TX_CLK
              - {IDF_TARGET_SOC_RGMII_TX_CLK}

            * - TX_CTL
              - {IDF_TARGET_SOC_RGMII_TX_CTL}

            * - TXD0
              - {IDF_TARGET_SOC_RGMII_TXD0}

            * - TXD1
              - {IDF_TARGET_SOC_RGMII_TXD1}

            * - TXD2
              - {IDF_TARGET_SOC_RGMII_TXD2}

            * - TXD3
              - {IDF_TARGET_SOC_RGMII_TXD3}

            * - RX_CLK
              - {IDF_TARGET_SOC_RGMII_RX_CLK}

            * - RX_CTL
              - {IDF_TARGET_SOC_RGMII_RX_CTL}

            * - RXD0
              - {IDF_TARGET_SOC_RGMII_RXD0}

            * - RXD1
              - {IDF_TARGET_SOC_RGMII_RXD1}

            * - RXD2
              - {IDF_TARGET_SOC_RGMII_RXD2}

            * - RXD3
              - {IDF_TARGET_SOC_RGMII_RXD3}

            * - PHY_REF_CLK
              - {IDF_TARGET_SOC_PHY_REF_CLK_GPIO}

Configuration Parameters
------------------------

You need to set up the necessary parameters for MAC and PHY respectively based on your Ethernet board design, and then combine the two together to complete the driver installation.

MAC Configuration
^^^^^^^^^^^^^^^^^

    Basic common configuration for MAC layer is described in :cpp:class:`eth_mac_config_t`, including:

    .. list::

        * :cpp:member:`eth_mac_config_t::sw_reset_timeout_ms`: software reset timeout value, in milliseconds. Typically, MAC reset should be finished within 100 ms.

        * :cpp:member:`eth_mac_config_t::rx_task_stack_size` and :cpp:member:`eth_mac_config_t::rx_task_prio`: the MAC driver creates a dedicated task to process incoming packets. These two parameters are used to set the stack size and priority of the task.

        * :cpp:member:`eth_mac_config_t::flags`: specifying extra features that the MAC driver should have, it could be useful in some special situations. The value of this field can be OR'd with macros prefixed with ``ETH_MAC_FLAG_``. For example, if the MAC driver should work when the cache is disabled, then you should configure this field with :c:macro:`ETH_MAC_FLAG_WORK_WITH_CACHE_DISABLE`.

    .. only:: SOC_EMAC_SUPPORTED

        Specific configuration for **internal MAC module** is described in :cpp:class:`eth_esp32_emac_config_t`, including:

        .. list::

            * :cpp:member:`eth_esp32_emac_config_t::smi_mdc_gpio_num` and :cpp:member:`eth_esp32_emac_config_t::smi_mdio_gpio_num`: the GPIO number used to connect the SMI signals.

            :not SOC_EMAC_SUPPORT_1000M: * :cpp:member:`eth_esp32_emac_config_t::interface`: configuration of MAC Data interface to PHY (MII/RMII).
            :SOC_EMAC_SUPPORT_1000M: * :cpp:member:`eth_esp32_emac_config_t::interface`: configuration of MAC Data interface to PHY (RMII/RGMII).

            :not SOC_EMAC_SUPPORT_1000M: * :cpp:member:`eth_esp32_emac_config_t::clock_config`: configuration of EMAC Interface clock (``REF_CLK`` mode and GPIO number in case of RMII).
            :SOC_EMAC_SUPPORT_1000M: * :cpp:member:`eth_esp32_emac_config_t::clock_config`: configuration of EMAC Interface clock (``REF_CLK`` mode and GPIO number in case of RMII, or ``RX_CLK``, ``TX_CLK`` and optional ``PHY_REF_CLK`` GPIO numbers in case of RGMII).

            * :cpp:member:`eth_esp32_emac_config_t::intr_priority`: sets the priority of the MAC interrupt. If it is set to ``0`` or a negative value, the driver will allocate an interrupt with a default priority. Otherwise, the driver will use the given priority. Note that *Low* and *Medium* interrupt priorities (1 to 3) can be set since these can be handled in C.

            :SOC_EMAC_USE_MULTI_IO_MUX and not SOC_EMAC_SUPPORT_1000M: * :cpp:member:`eth_esp32_emac_config_t::emac_dataif_gpio`: configuration of EMAC MII/RMII data plane GPIO numbers.
            :SOC_EMAC_USE_MULTI_IO_MUX and SOC_EMAC_SUPPORT_1000M: * :cpp:member:`eth_esp32_emac_config_t::emac_dataif_gpio`: configuration of EMAC RMII/RGMII data plane GPIO numbers.

            :not SOC_EMAC_RMII_CLK_OUT_INTERNAL_LOOPBACK: * :cpp:member:`eth_esp32_emac_config_t::clock_config_out_in`: configuration of EMAC input interface clock when ``REF_CLK`` signal is generated internally by the ESP chip and is looped back to the EMAC externally. The mode must be always configured to :cpp:enumerator:`emac_rmii_clock_mode_t::EMAC_CLK_EXT_IN`. This option is valid only when configuration of :cpp:member:`eth_esp32_emac_config_t::clock_config` is set to :cpp:enumerator:`emac_rmii_clock_mode_t::EMAC_CLK_OUT` and internal clock and GPIO which is not directly associated with EMAC is used. See :ref:`rmii-interface` for RMII clock configuration and hardware requirements.

        Memory Considerations when Using Internal MAC
        ^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

        The internal MAC subsystem transfers data to and from the CPU domain via DMA using a linked list of descriptors. There are two types of descriptors: Transmit and Receive. Based on its type, a descriptor holds status information about the received or transmitted frame or provides controls for transmission. Each descriptor also contains pointers to the current data buffer and the next descriptor. As such, a single EMAC DMA descriptor has size of {IDF_TARGET_SOC_DMA_DESC_SIZE} in DMA-capable memory.

        The default configuration should cover most use cases. However, certain scenarios may require configuring the Ethernet DMA memory utilization to suit specific needs. Typical problems may arise in the following situations:

        .. list::

            * **Short and frequent frames dominate network traffic**: If your network traffic primarily consists of very short and frequently transmitted/received frames, you may observe issues such as lower-than-expected throughput (despite the rated 100 Mbps) and missed frames during reception. On transmission, the socket send API may return ``errno`` equal to ``ENOMEM``, accompanied by the `insufficient TX buffer size` message (if debug log level is enabled). This is because the default memory configuration is optimized for larger frames; :menuitem:`CONFIG_ETH_DMA_BUFFER_SIZE` is set to 512 bytes by default to ensure a better *data buffer* to *descriptor* size overhead ratio. The solution is to increase :menuitem:`CONFIG_ETH_DMA_RX_BUFFER_NUM` or :menuitem:`CONFIG_ETH_DMA_TX_BUFFER_NUM`. Additionally, consider decreasing :menuitem:`CONFIG_ETH_DMA_BUFFER_SIZE` to match the typical frame size in your network to maintain a reasonable memory footprint of the Ethernet driver.

            * **High throughput leads to buffer exhaustion**: If the socket send API intermittently returns ``errno`` equal to ``ENOMEM``, accompanied by the `insufficient TX buffer size` message (if debug log level is enabled), and the throughput is close to the rated 100 Mbps, this likely indicates nearing hardware limitations. In such case, the hardware cannot keep up with the transmission requests. The solution is to increase :menuitem:`CONFIG_ETH_DMA_TX_BUFFER_NUM` to buffer more frames and mitigate temporary peaks in transmission requests. However, this will not help if the requested traffic consistently exceeds the rated throughput. In such situations, the only solution is to limit the bandwidth by software means at the application level.

PHY Configuration
^^^^^^^^^^^^^^^^^
    Configuration for PHY is described in :cpp:class:`eth_phy_config_t`, including:

    .. list::

        * :cpp:member:`eth_phy_config_t::phy_addr`: multiple PHY devices can share the same SMI bus, so each PHY needs a unique address. Usually, this address is configured during hardware design by pulling up/down some PHY strapping pins. You can set the value from ``0`` to ``15`` based on your Ethernet board. Especially, if the SMI bus is shared by only one PHY device, setting this value to ``-1`` can enable the driver to detect the PHY address automatically.

        * :cpp:member:`eth_phy_config_t::reset_timeout_ms`: reset timeout value, in milliseconds. Typically, PHY reset should be finished within 100 ms.

        * :cpp:member:`eth_phy_config_t::autonego_timeout_ms`: auto-negotiation timeout value, in milliseconds. The Ethernet driver starts negotiation with the peer Ethernet node automatically, to determine to duplex and speed mode. This value usually depends on the ability of the PHY device on your board.

        * :cpp:member:`eth_phy_config_t::reset_gpio_num`: if your board also connects the PHY reset pin to one of the GPIO, then set it here. Otherwise, set this field to ``-1``.

        * :cpp:member:`eth_phy_config_t::hw_reset_assert_time_us`: Time the PHY reset pin is asserted in usec. Set this field to ``0`` to use chip specific default timing.

        * :cpp:member:`eth_phy_config_t::post_hw_reset_delay_ms`: Time to wait after the PHY hardware reset is done in msec. Set this field to ``0`` to use chip specific default timing. Set this field to ``-1`` to not wait after the PHY hardware reset.

    * :cpp:member:`eth_phy_config_t::hold_reset_gpio`: set ``true`` to keep the PHY reset pin deasserted when GPIO is powered down in Light-sleep. Default is ``false``. PHY creation fails if the reset GPIO cannot be held.

      .. warning::
          The hold survives a panic or other CPU reset. The PHY reset pin stays deasserted across the following boot, so any signal that depends on the PHY remaining in reset during startup (for example a clock on a strapping pin) may be driven unexpectedly.

ESP-IDF provides a default configuration for MAC and PHY in macro :c:macro:`ETH_MAC_DEFAULT_CONFIG` and :c:macro:`ETH_PHY_DEFAULT_CONFIG`.


Create MAC and PHY Instance
---------------------------

The Ethernet driver is implemented in an Object-Oriented style. Any operation on MAC and PHY should be based on the instance of the two.

.. only:: SOC_EMAC_SUPPORTED

    Internal EMAC + External PHY
    ^^^^^^^^^^^^^^^^^^^^^^^^^^^^

    .. highlight:: c

    ::

        eth_mac_config_t mac_config = ETH_MAC_DEFAULT_CONFIG();                      // apply default common MAC configuration
        eth_esp32_emac_config_t esp32_emac_config = ETH_ESP32_EMAC_DEFAULT_CONFIG(); // apply default vendor-specific MAC configuration
        esp32_emac_config.smi_gpio.mdc_num = CONFIG_ETHERNET_MDC_GPIO;               // alter the GPIO used for MDC signal
        esp32_emac_config.smi_gpio.mdio_num = CONFIG_ETHERNET_MDIO_GPIO;             // alter the GPIO used for MDIO signal
        esp_eth_mac_t *mac = esp_eth_mac_new_esp32(&esp32_emac_config, &mac_config); // create MAC instance

        eth_phy_config_t phy_config = ETH_PHY_DEFAULT_CONFIG();      // apply default PHY configuration
        phy_config.phy_addr = CONFIG_ETHERNET_PHY_ADDR;              // alter the PHY address according to your board design
        phy_config.reset_gpio_num = CONFIG_ETHERNET_PHY_RST_GPIO;    // alter the GPIO used for PHY reset
        esp_eth_phy_t *phy = esp_eth_phy_new_generic(&phy_config);   // create generic PHY instance

    .. note::
        Any Ethernet PHY chip compliant with IEEE 802.3 can be used when creating new PHY instance with :cpp:func:`esp_eth_phy_new_generic`. However, while basic functionality should always work, some specific features might be limited, even if the PHY meets IEEE 802.3 standard. A typical example is loopback functionality, where certain PHYs may require setting a specific speed mode to operate correctly. If this is the concern and you need PHY driver specifically tailored to your chip needs, use drivers for PHY chips the ESP-IDF already officially supports or consult with :ref:`Custom PHY Driver <custom-phy-driver>` section to create a new custom driver.

    .. tip::
        Espressif provides drivers for several specific Ethernet PHY chips in the `esp-eth-drivers <https://github.com/espressif/esp-eth-drivers>`_ repository. Drivers are distributed as components and are available in the `ESP Component Registry <https://components.espressif.com/>`_.

    Runtime MAC Clock Configuration
    ^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

    EMAC ``REF_CLK`` is configured from the user application code.

    .. only:: esp32

        .. code-block:: c

            eth_esp32_emac_config_t esp32_emac_config = ETH_ESP32_EMAC_DEFAULT_CONFIG();
            esp32_emac_config.interface = EMAC_DATA_INTERFACE_RMII;
            esp32_emac_config.clock_config.rmii.clock_mode = EMAC_CLK_OUT;
            esp32_emac_config.clock_config.rmii.clock_gpio = 17;
            esp_eth_mac_t *mac = esp_eth_mac_new_esp32(&esp32_emac_config, &mac_config);

    .. only:: esp32p4

        On ESP32-P4, the internally generated clock output must be looped back to an RMII clock input externally.

        .. code-block:: c

            eth_esp32_emac_config_t esp32_emac_config = ETH_ESP32_EMAC_DEFAULT_CONFIG();
            esp32_emac_config.interface = EMAC_DATA_INTERFACE_RMII;
            esp32_emac_config.clock_config.rmii.clock_mode = EMAC_CLK_OUT;
            esp32_emac_config.clock_config.rmii.clock_gpio = 23;
            esp32_emac_config.clock_config_out_in.rmii.clock_mode = EMAC_CLK_EXT_IN;
            esp32_emac_config.clock_config_out_in.rmii.clock_gpio = 32;
            esp_eth_mac_t *mac = esp_eth_mac_new_esp32(&esp32_emac_config, &mac_config);

    .. only:: esp32s31

        .. code-block:: c

            eth_esp32_emac_config_t esp32_emac_config = ETH_ESP32_EMAC_DEFAULT_CONFIG();
            esp32_emac_config.interface = EMAC_DATA_INTERFACE_RMII;
            esp32_emac_config.clock_config.rmii.clock_mode = EMAC_CLK_OUT;
            esp32_emac_config.clock_config.rmii.clock_gpio = 13;
            esp_eth_mac_t *mac = esp_eth_mac_new_esp32(&esp32_emac_config, &mac_config);


SPI-Ethernet Module
^^^^^^^^^^^^^^^^^^^

.. highlight:: c

::

    eth_mac_config_t mac_config = ETH_MAC_DEFAULT_CONFIG();      // apply default common MAC configuration
    eth_phy_config_t phy_config = ETH_PHY_DEFAULT_CONFIG();      // apply default PHY configuration
    phy_config.phy_addr = CONFIG_ETHERNET_PHY_ADDR;              // alter the PHY address according to your board design
    phy_config.reset_gpio_num = CONFIG_ETHERNET_PHY_RST_GPIO;    // alter the GPIO used for PHY reset
    // Install GPIO interrupt service (as the SPI-Ethernet module is interrupt-driven)
    gpio_install_isr_service(0);
    // SPI bus configuration
    spi_device_handle_t spi_handle = NULL;
    spi_bus_config_t buscfg = {
        .miso_io_num = CONFIG_ETHERNET_SPI_MISO_GPIO,
        .mosi_io_num = CONFIG_ETHERNET_SPI_MOSI_GPIO,
        .sclk_io_num = CONFIG_ETHERNET_SPI_SCLK_GPIO,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(CONFIG_ETHERNET_SPI_HOST, &buscfg, 1));
    // Configure SPI device
    spi_device_interface_config_t spi_devcfg = {
        .mode = 0,
        .clock_speed_hz = CONFIG_ETHERNET_SPI_CLOCK_MHZ * 1000 * 1000,
        .spics_io_num = CONFIG_ETHERNET_SPI_CS_GPIO,
        .queue_size = 20
    };
    /* dm9051 ethernet driver is based on spi driver */
    eth_dm9051_config_t dm9051_config = ETH_DM9051_DEFAULT_CONFIG(CONFIG_ETHERNET_SPI_HOST, &spi_devcfg);
    dm9051_config.int_gpio_num = CONFIG_ETHERNET_SPI_INT_GPIO;
    esp_eth_mac_t *mac = esp_eth_mac_new_dm9051(&dm9051_config, &mac_config);
    esp_eth_phy_t *phy = esp_eth_phy_new_dm9051(&phy_config);


.. note::
    * When creating MAC and PHY instances for SPI-Ethernet modules (e.g., DM9051), the constructor function must have the same suffix (e.g., `esp_eth_mac_new_dm9051` and `esp_eth_phy_new_dm9051`). This is because we don not have other choices but the integrated PHY.

    * The SPI device configuration (i.e., `spi_device_interface_config_t`) may slightly differ for other Ethernet modules or to meet SPI timing on specific PCB. Please check out your module's specs and the examples in ESP-IDF.

.. tip::
    Espressif provides drivers for various SPI-Ethernet modules in the `esp-eth-drivers <https://github.com/espressif/esp-eth-drivers>`_ repository. Drivers are distributed as components and are available in the `ESP Component Registry <https://components.espressif.com/>`_.

Install Driver
--------------

To install the Ethernet driver, we need to combine the instance of MAC and PHY and set some additional high-level configurations (i.e., not specific to either MAC or PHY) in :cpp:class:`esp_eth_config_t`:

* :cpp:member:`esp_eth_config_t::mac`: instance that created from MAC generator (e.g., :cpp:func:`esp_eth_mac_new_esp32`).

* :cpp:member:`esp_eth_config_t::phy`: instance that created from PHY generator (e.g., :cpp:func:`esp_eth_phy_new_generic`).

* :cpp:member:`esp_eth_config_t::check_link_period_ms`: Ethernet driver starts an OS timer to check the link status periodically, this field is used to set the interval, in milliseconds.

* :cpp:member:`esp_eth_config_t::stack_input` or :cpp:member:`esp_eth_config_t::stack_input_info`: In most Ethernet IoT applications, any Ethernet frame received by a driver should be passed to the upper layer (e.g., TCP/IP stack). This field is set to a function that is responsible to deal with the incoming frames. You can even update this field at runtime via function :cpp:func:`esp_eth_update_input_path` after driver installation.

* :cpp:member:`esp_eth_config_t::on_lowlevel_init_done` and :cpp:member:`esp_eth_config_t::on_lowlevel_deinit_done`: These two fields are used to specify the hooks which get invoked when low-level hardware has been initialized or de-initialized.

ESP-IDF provides a default configuration for driver installation in macro :c:macro:`ETH_DEFAULT_CONFIG`.

.. highlight:: c

::

    esp_eth_config_t config = ETH_DEFAULT_CONFIG(mac, phy); // apply default driver configuration
    esp_eth_handle_t eth_handle = NULL; // after the driver is installed, we will get the handle of the driver
    esp_eth_driver_install(&config, &eth_handle); // install driver

The Ethernet driver also includes an event-driven model, which sends useful and important events to user space. We need to initialize the event loop before installing the Ethernet driver. For more information about event-driven programming, please refer to :doc:`ESP Event <../system/esp_event>`.

.. highlight:: c

::

    /** Event handler for Ethernet events */
    static void eth_event_handler(void *arg, esp_event_base_t event_base,
                                  int32_t event_id, void *event_data)
    {
        uint8_t mac_addr[6] = {0};
        /* we can get the ethernet driver handle from event data */
        esp_eth_handle_t eth_handle = *(esp_eth_handle_t *)event_data;

        switch (event_id) {
        case ETHERNET_EVENT_CONNECTED:
            esp_eth_ioctl(eth_handle, ETH_CMD_G_MAC_ADDR, mac_addr);
            ESP_LOGI(TAG, "Ethernet Link Up");
            ESP_LOGI(TAG, "Ethernet HW Addr %02x:%02x:%02x:%02x:%02x:%02x",
                        mac_addr[0], mac_addr[1], mac_addr[2], mac_addr[3], mac_addr[4], mac_addr[5]);
            break;
        case ETHERNET_EVENT_DISCONNECTED:
            ESP_LOGI(TAG, "Ethernet Link Down");
            break;
        case ETHERNET_EVENT_START:
            ESP_LOGI(TAG, "Ethernet Started");
            break;
        case ETHERNET_EVENT_STOP:
            ESP_LOGI(TAG, "Ethernet Stopped");
            break;
        default:
            break;
        }
    }

    esp_event_loop_create_default(); // create a default event loop that runs in the background
    esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID, &eth_event_handler, NULL); // register Ethernet event handler (to deal with user-specific stuff when events like link up/down happened)

Start Ethernet Driver
---------------------

After driver installation, we can start Ethernet immediately.

.. highlight:: c

::

    esp_eth_start(eth_handle); // start Ethernet driver state machine

.. _connect-driver-to-stack:

Connect Driver to TCP/IP Stack
------------------------------

Up until now, we have installed the Ethernet driver. From the view of OSI (Open System Interconnection), we are still on level 2 (i.e., Data Link Layer). While we can detect link up and down events and gain MAC address in user space, it is infeasible to obtain the IP address, let alone send an HTTP request. The TCP/IP stack used in ESP-IDF is called LwIP. For more information about it, please refer to :doc:`LwIP <../../api-guides/lwip>`.

To connect the Ethernet driver to TCP/IP stack, follow these three steps:

1. Create a network interface for the Ethernet driver
2. Attach the network interface to the Ethernet driver
3. Register IP event handlers

For more information about the network interface, please refer to :doc:`Network Interface <esp_netif>`.

.. highlight:: c

::

    /** Event handler for IP_EVENT_ETH_GOT_IP */
    static void got_ip_event_handler(void *arg, esp_event_base_t event_base,
                                     int32_t event_id, void *event_data)
    {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *) event_data;
        const esp_netif_ip_info_t *ip_info = &event->ip_info;

        ESP_LOGI(TAG, "Ethernet Got IP Address");
        ESP_LOGI(TAG, "~~~~~~~~~~~");
        ESP_LOGI(TAG, "ETHIP:" IPSTR, IP2STR(&ip_info->ip));
        ESP_LOGI(TAG, "ETHMASK:" IPSTR, IP2STR(&ip_info->netmask));
        ESP_LOGI(TAG, "ETHGW:" IPSTR, IP2STR(&ip_info->gw));
        ESP_LOGI(TAG, "~~~~~~~~~~~");
    }

    esp_netif_init()); // Initialize TCP/IP network interface (should be called only once in application)
    esp_netif_config_t cfg = ESP_NETIF_DEFAULT_ETH(); // apply default network interface configuration for Ethernet
    esp_netif_t *eth_netif = esp_netif_new(&cfg); // create network interface for Ethernet driver

    esp_netif_attach(eth_netif, esp_eth_new_netif_glue(eth_handle)); // attach Ethernet driver to TCP/IP stack
    esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, &got_ip_event_handler, NULL); // register user defined IP event handlers
    esp_eth_start(eth_handle); // start Ethernet driver state machine

.. warning::
    It is recommended to fully initialize the Ethernet driver and network interface before registering the user's Ethernet/IP event handlers, i.e., register the event handlers as the last thing prior to starting the Ethernet driver. Such an approach ensures that Ethernet/IP events get executed first by the Ethernet driver or network interface so the system is in the expected state when executing the user's handlers.

.. _misc-operation-of-driver:

Misc Control of Ethernet Driver
-------------------------------

The following functions should only be invoked after the Ethernet driver has been installed.

* Stop Ethernet driver: :cpp:func:`esp_eth_stop`
* Update Ethernet data input path: :cpp:func:`esp_eth_update_input_path`
* Misc get/set of Ethernet driver attributes: :cpp:func:`esp_eth_ioctl`

.. highlight:: c

::

    /* get MAC address */
    uint8_t mac_addr[6];
    memset(mac_addr, 0, sizeof(mac_addr));
    esp_eth_ioctl(eth_handle, ETH_CMD_G_MAC_ADDR, mac_addr);
    ESP_LOGI(TAG, "Ethernet MAC Address: %02x:%02x:%02x:%02x:%02x:%02x",
             mac_addr[0], mac_addr[1], mac_addr[2], mac_addr[3], mac_addr[4], mac_addr[5]);

    /* get PHY address */
    int phy_addr = -1;
    esp_eth_ioctl(eth_handle, ETH_CMD_G_PHY_ADDR, &phy_addr);
    ESP_LOGI(TAG, "Ethernet PHY Address: %d", phy_addr);

.. _time-stamping:

.. only:: SOC_EMAC_IEEE1588V2_SUPPORTED

    EMAC Hardware Time Stamping
    ---------------------------

    Time stamping in EMAC allows precise tracking of when Ethernet frames are transmitted or received. Hardware time stamping is crucial for applications like Precision Time Protocol (PTP) because it minimizes jitter and inaccuracies that can occur when relying on software time stamps. Embedded time stamps in hardware avoid delays introduced by software layers or processing overhead. Therefore, it ensures nanosecond-level precision.

    .. warning::

        Time stamp associated API is currently in **"Experimental Feature"** state so be aware it may change with future releases.

    The basic way how to enable time stamping, get and set time in the EMAC is demonstrated below.

    .. highlight:: c

    ::

        esp_eth_mac_t *mac;
        esp_eth_get_mac_instance(eth_hndl, &mac);

        // Enable hardware time stamping
        eth_mac_ptp_config_t ptp_cfg = ETH_MAC_ESP_PTP_DEFAULT_CONFIG();
        esp_eth_mac_ptp_enable(mac, &ptp_cfg);

        // Get current EMAC time
        eth_mac_time_t ptp_time;
        esp_eth_mac_get_ptp_time(mac, &ptp_time);

        // Set EMAC time
        ptp_time = {
            .seconds = 42,
            .nanoseconds = 0
        };
        esp_eth_mac_set_ptp_time(mac, &ptp_time);

    The PTP module be can configured as follows:

    .. list::
        * :cpp:member:`eth_mac_ptp_config_t::clk_src`: Clock source for PTP. Select one of the clock sources offered by the :cpp:type:`soc_periph_emac_ptp_clk_src_t` enumeration.

        * :cpp:member:`eth_mac_ptp_config_t::clk_src_period_ns`: Period of the clock source for PTP in nanoseconds. For example, if the clock source is 40MHz, the period is 25ns.

        * :cpp:member:`eth_mac_ptp_config_t::required_accuracy_ns`: Required accuracy for PTP in nanoseconds. The required accuracy must be worse than clock source for PTP. For example, if the clock source is 40MHz (25ns period), the required accuracy is 40ns.

        * :cpp:member:`eth_mac_ptp_config_t::roll_type`: Rollover mode (digital or binary) for subseconds register. The binary rollover mode is recommended as it provides a more precise time synchronization.

    Time stamps for transmitted and received frames can be accessed via the last argument of the registered :cpp:member:`esp_eth_config_t::stack_input_info` function for the receive path, and via the ``ctrl`` argument of the :cpp:func:`esp_eth_transmit_ctrl_bufs` function for the transmit path. However, a more user-friendly approach to retrieve time stamp information in user space is by utilizing the L2 TAP :ref:`Extended Buffer <esp_netif_l2tap_ext_buff>` mechanism.

    You have an option to schedule event at precise point in time by registering callback function and configuring a target time when the event is supposed to be fired. Note that the callback function is then called from ISR context so it should be as brief as possible.

    .. highlight:: c

    ::

        // Register the callback function
        esp_eth_mac_set_target_time_cb(mac, ts_callback);

        // Set time when event is triggered
        eth_mac_time_t mac_target_time = {
            .seconds = 42,
            .nanoseconds = 0
        };
        esp_eth_mac_set_target_time(mac, &mac_target_time);

    Alternatively, the PTP-synchronized time can be exposed via a PPS (Pulse-Per-Second) signal on a GPIO. This provides a precise hardware time reference that can be used to synchronize external devices, align independent clock domains, or drive time-critical processes outside the ESP32 chip series. As the name suggests, the PPS signal is a pulse that occurs once per second by default. However, the frequency can be adjusted by setting the PPS0 output frequency using the :cpp:func:`esp_eth_mac_set_pps_out_freq` function. The command accepts an integer value in the range of 0-16384, where 0 = 1PPS (narrow pulse), other values generate square clock signal. The clock frequency must be power of two and less than or equal to 16384 Hz. Note that due to non-linear toggling of bits in the digital rollover mode, the actual frequency is an average number (duty cycle differs from 50% in overall one second period). This behavior does not apply to the binary rollover mode and so this mode is recommended. The PPS signal can be configured to be output at a GPIO using the :cpp:func:`esp_eth_mac_set_pps_out_gpio` function.

    .. only:: esp32p4

        .. note::
            The PPS signal output on GPIO pin is available starting from ESP32-P4 silicon revision 3.

.. _flow-control:

Flow Control
------------

Ethernet on MCU usually has a limitation in the number of frames it can handle during network congestion, because of the limitation in RAM size. A sending station might be transmitting data faster than the peer end can accept it. The ethernet flow control mechanism allows the receiving node to signal the sender requesting the suspension of transmissions until the receiver catches up. The magic behind that is the pause frame, which was defined in IEEE 802.3x.

Pause frame is a special Ethernet frame used to carry the pause command, whose EtherType field is ``0x8808``, with the Control opcode set to ``0x0001``. Only stations configured for full-duplex operation may send pause frames. When a station wishes to pause the other end of a link, it sends a pause frame to the 48-bit reserved multicast address of ``01-80-C2-00-00-01``. The pause frame also includes the period of pause time being requested, in the form of a two-byte integer, ranging from ``0`` to ``65535``.

After the Ethernet driver installation, the flow control feature is disabled by default. You can enable it by:

.. highlight:: c

::

    bool flow_ctrl_enable = true;
    esp_eth_ioctl(eth_handle, ETH_CMD_S_FLOW_CTRL, &flow_ctrl_enable);

One thing that should be kept in mind is that the pause frame ability is advertised to the peer end by PHY during auto-negotiation. The Ethernet driver sends a pause frame only when both sides of the link support it.

.. -------------------------------- Examples -----------------------------------

Application Examples
--------------------

  * :example:`ethernet/basic` demonstrates how to use the Ethernet driver, covering driver installation, attaching it to `esp_netif`, sending DHCP requests, and obtaining a pingable IP address.

  * :example:`ethernet/iperf` demonstrates how to use the Ethernet capabilities to measure the throughput/bandwidth using iPerf.

  * :example:`ethernet/ptp` demonstrates the use of Precision Time Protocol (PTP) for time synchronization over Ethernet.

  * :example:`ethernet/eth_802_1x` demonstrates how to secure an Ethernet link with IEEE 802.1X authentication and MACsec encryption, using the experimental Ethernet security session API.

  * :example:`network/vlan_support` demonstrates how to create virtual network interfaces over Ethernet, including VLAN and non-VLAN interfaces.

  * :example:`network/sta2eth` demonstrates how to create a 1-to-1 bridge using a Wi-Fi station and a wired interface such as Ethernet or USB.

  * :example:`network/simple_sniffer` demonstrates how to use Wi-Fi and Ethernet in sniffer mode to capture packets and save them in PCAP format.

  * :example:`network/eth2ap` demonstrates how to implement a bridge that forwards packets between an Ethernet port and a Wi-Fi AP interface. It uses {IDF_TARGET_NAME} to create a 1-to-many connection between Ethernet and Wi-Fi without initializing the TCP/IP stack.

  * :example:`network/bridge` demonstrates how to use the LwIP IEEE 802.1D bridge to forward Ethernet frames between multiple network segments based on MAC addresses.

  * Most protocol examples should also work for Ethernet: :example:`protocols`.

.. ------------------------------ Advanced Topics -------------------------------

.. _advanced-topics:

Advanced Topics
---------------

.. _internal-emac-light-sleep-policy:

.. only:: SOC_EMAC_SUPPORT_SLEEP_RETENTION

    Internal EMAC Light-sleep Policy
    ^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

    Select the internal MAC's Light-sleep behavior with :cpp:member:`eth_esp32_emac_config_t::sleep_mode` before calling :cpp:func:`esp_eth_mac_new_esp32`. These options describe what happens if the chip does enter Light-sleep. They do not turn on automatic Light-sleep.

    .. list::

        * :cpp:enumerator:`EMAC_SLEEP_MODE_NO_SLEEP` does not back up EMAC registers and allocates no retention memory. Instead, on targets with a separate connectivity power domain, the driver keeps ``ESP_PD_DOMAIN_CNNT`` powered for as long as the MAC object exists, so the EMAC keeps its state across Light-sleep at the cost of higher sleep current.
        * :cpp:enumerator:`EMAC_SLEEP_MODE_ALLOW_PD` stops EMAC for Light-sleep, backs up its registers, and restores them on wakeup. On wakeup, EMAC must complete a software reset with **all clocks running** before its registers are restored. Therefore, this mode requires RMII with an external reference clock (:cpp:enumerator:`EMAC_CLK_EXT_IN`) that remains available during the retention restore sequence. :cpp:func:`esp_eth_mac_new_esp32` rejects this mode for other than RMII clock input mode. :menuitem:`CONFIG_PM_POWER_DOWN_PERIPHERAL_IN_LIGHT_SLEEP` is also required.
        :SOC_PM_SUPPORT_EMAC_WAKEUP: * :cpp:enumerator:`EMAC_SLEEP_MODE_MAC_WAKE_ON_LAN` keeps ``ESP_PD_DOMAIN_CNNT`` powered and in active mode for as long as the MAC object exists, and enables EMAC as a Light-sleep wakeup source. On Light-sleep entry the retention sequence stops the transmit path, enables magic-packet detection, and places EMAC in power-down mode so the MAC can decode a magic packet and wake the chip. On wakeup it leaves power-down. The receive clock must keep running during Light-sleep. Since light-sleep powers down the PLLs, high speed clocks generated by the {IDF_TARGET_NAME} stops. Therefore use RMII with an external reference clock (:cpp:enumerator:`EMAC_CLK_EXT_IN`), or MII/RGMII where the PHY supplies the receive clock from its own reference. :cpp:func:`esp_eth_mac_new_esp32` rejects RMII clock output for this mode. :menuitem:`CONFIG_PM_POWER_DOWN_PERIPHERAL_IN_LIGHT_SLEEP` is also required.
        :not SOC_PM_SUPPORT_EMAC_WAKEUP: * :cpp:enumerator:`EMAC_SLEEP_MODE_MAC_WAKE_ON_LAN` is not supported on {IDF_TARGET_NAME}. Selecting this mode results in an error and :cpp:func:`esp_eth_mac_new_esp32` returns ``NULL``.

    .. only:: esp32s31

        .. note::
            :cpp:enumerator:`EMAC_SLEEP_MODE_MAC_WAKE_ON_LAN` can receive the magic packet only on {IDF_TARGET_SOC_CNNT_GPIO_RANGE}. These pins remain operational when Light-sleep powers down the TOP domain. The receive signals in this range are RMII ``REF_CLK``, ``CRS_DV``, ``RXD0`` and ``RXD1``, or RGMII ``RX_CLK``, ``RX_CTL`` and ``RXD0`` to ``RXD3``.

    :c:macro:`ETH_ESP32_EMAC_DEFAULT_CONFIG` selects ``NO_SLEEP`` by default. Applications can explicitly select another supported mode::

        eth_esp32_emac_config_t emac_config = ETH_ESP32_EMAC_DEFAULT_CONFIG();
        emac_config.sleep_mode = EMAC_SLEEP_MODE_ALLOW_PD;

    With :menuitem:`CONFIG_PM_ENABLE`, every sleep mode holds the same ``ESP_PM_APB_FREQ_MAX`` lock while the MAC is started. That keeps the CSR/DMA bus clock in a supported Dynamic Frequency Scaling (DFS) node and blocks automatic Light-sleep while the interface is running. The lock is released on stop of the MAC (and on deinit as a fallback). Explicit :cpp:func:`esp_light_sleep_start` is not gated by this lock; use :cpp:member:`eth_esp32_emac_config_t::sleep_mode` to choose how EMAC is retained across that sleep.

    These policies apply to Light-sleep. They do not preserve an Ethernet driver instance across Deep-sleep. The external PHY's power policy must be handled separately.

    When Light-sleep also powers down the GPIO/IOMUX domain, enable :cpp:member:`eth_phy_config_t::hold_reset_gpio` so the PHY reset pin does not glitch. The hold also survives a panic reset; see the PHY configuration warning.

    .. note::
        Even when EMAC is configured to :cpp:enumerator:`EMAC_SLEEP_MODE_NO_SLEEP` and the CNNT power domain stays up during Light-sleep, you still need to hold the PHY reset pin if the GPIO/IOMUX domain is powered down.

.. _custom-phy-driver:

Custom PHY Driver
^^^^^^^^^^^^^^^^^

There are multiple PHY manufacturers with wide portfolios of chips available. The ESP-IDF supports ``Generic PHY`` and also several specific PHY chips however one can easily get to a point where none of them satisfies the user's actual needs due to price, features, stock availability, etc.

Luckily, a management interface between EMAC and PHY is standardized by IEEE 802.3 in Section 22.2.4 Management Functions. It defines provisions of the so-called "MII Management Interface" to control the PHY and gather status from the PHY. A set of management registers is defined to control chip behavior, link properties, auto-negotiation configuration, etc. This basic management functionality is addressed by :component_file:`esp_eth/src/phy/esp_eth_phy_802_3.c` in ESP-IDF and so it makes the creation of a new custom PHY chip driver quite a simple task.

.. note::
    Always consult with PHY datasheet since some PHY chips may not comply with IEEE 802.3, Section 22.2.4. It does not mean you are not able to create a custom PHY driver, but it just requires more effort. You will have to define all PHY management functions.

The majority of PHY management functionality required by the ESP-IDF Ethernet driver is covered by the :component_file:`esp_eth/src/phy/esp_eth_phy_802_3.c`. However, the following may require developing chip-specific management functions:

    * Link status which is almost always chip-specific
    * Chip initialization, even though not strictly required, should be customized to at least ensure that the expected chip is used
    * Chip-specific features configuration

**Steps to create a custom PHY driver:**

1. Define vendor-specific registry layout based on the PHY datasheet.
2. Prepare derived PHY management object info structure which:

    * must contain at least parent IEEE 802.3 :cpp:class:`phy_802_3_t` object
    * optionally contain additional variables needed to support non-IEEE 802.3 or customized functionality.

3. Define chip-specific management call-back functions.
4. Initialize parent IEEE 802.3 object and re-assign chip-specific management call-back functions.

Once you finish the new custom PHY driver implementation, consider sharing it among other users via `ESP Component Registry <https://components.espressif.com/>`_.

.. _ethernet-sublayer:

Ethernet Sublayer
^^^^^^^^^^^^^^^^^

The Ethernet sublayer is an optional layer between one physical Ethernet driver (``esp_eth_handle_t``) and one or more ``esp_netif`` instances. It owns the driver RX input path, distributes Ethernet events to attached interfaces, and can perform mid-path frame processing such as 802.1Q VLAN multiplexing and demultiplexing.

.. note::
    The Ethernet sublayer is an **experimental** feature. Enable :menuitem:`CONFIG_IDF_EXPERIMENTAL_FEATURES` and :menuitem:`CONFIG_ETH_SUBLAYER_SUPPORT` to use it. The API is under active development and may change in future ESP-IDF releases without a deprecation period.

For architecture details, configuration, and usage guidance, see :component_file:`esp_eth/src/sublayer/README.md`.

A working demonstration is available in :example:`ethernet/sublayer`, which shares one Ethernet driver between an untagged ``esp_netif`` and a tagged VLAN ``esp_netif``.

.. _ethernet-security:

Ethernet Security
^^^^^^^^^^^^^^^^^

The ``esp_eth_security`` component secures an Ethernet link with IEEE 802.1X authentication and MACsec (IEEE 802.1AE) encryption, using MKA (MACsec Key Agreement) to manage the keys. A security session controls one physical Ethernet driver through the :ref:`Ethernet sublayer <ethernet-sublayer>`. Until the link is secured, the session blocks all traffic except EAPOL frames.

.. note::
    Ethernet security is an **experimental** feature. Enable :menuitem:`CONFIG_IDF_EXPERIMENTAL_FEATURES`, then :menuitem:`CONFIG_ETH_802_1X_ENABLE` for 802.1X authentication and :menuitem:`CONFIG_ETH_MACSEC_MKA_ENABLE` for MACsec. The API may change in future ESP-IDF releases.

The session mode selects how the link is secured:

- :cpp:enumerator:`ESP_ETH_SECURITY_MODE_EAP_ONLY`: 802.1X authentication only. Frames are not encrypted.
- :cpp:enumerator:`ESP_ETH_SECURITY_MODE_MKA_PSK`: MACsec with a pre-shared key.
- :cpp:enumerator:`ESP_ETH_SECURITY_MODE_EAP_MKA`: 802.1X authentication first, then MACsec with a key derived from the authentication.

To set up a session:

1. Install the Ethernet driver and create the session with :cpp:func:`esp_eth_security_session_new`.
2. Pass the sublayer configuration to :cpp:func:`esp_eth_security_session_configure_sublayer`, then create the sublayer with ``esp_eth_sublayer_new()``.
3. Attach the network interfaces to the sublayer and start Ethernet.
4. Wait for :cpp:enumerator:`ESP_ETH_SECURITY_EVENT_READY` before using the network. :cpp:enumerator:`ESP_ETH_SECURITY_EVENT_AUTH_SUCCESS` only reports the end of the authentication. With ``ESP_ETH_SECURITY_MODE_EAP_MKA``, traffic stays blocked until MKA and MACsec are also set up.

To tear down a session:

1. Call :cpp:func:`esp_eth_security_session_quiesce`.
2. Stop Ethernet and wait for :cpp:enumerator:`ETHERNET_EVENT_STOP`.
3. Destroy the network interfaces, delete the sublayer, and then call :cpp:func:`esp_eth_security_session_del`.

.. ---------------------------- API Reference ----------------------------------

API Reference
-------------

.. include-build-file:: inc/eth_types.inc
.. include-build-file:: inc/esp_eth.inc
.. include-build-file:: inc/esp_eth_driver.inc
.. include-build-file:: inc/esp_eth_com.inc
.. include-build-file:: inc/esp_eth_mac.inc
.. include-build-file:: inc/esp_eth_mac_esp.inc
.. include-build-file:: inc/esp_eth_mac_spi.inc
.. include-build-file:: inc/esp_eth_phy.inc
.. include-build-file:: inc/esp_eth_phy_802_3.inc
.. include-build-file:: inc/esp_eth_netif_glue.inc
.. include-build-file:: inc/esp_eth_security_session.inc
.. include-build-file:: inc/esp_eth_security.inc
.. include-build-file:: inc/esp_eth_macsec.inc
