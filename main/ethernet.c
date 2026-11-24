#include "ethernet.h"

#include "esp_eth.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"

static const char *TAG = "espanfd_eth";

static esp_err_t update_phy_register(esp_eth_handle_t eth, uint32_t address,
                                     uint32_t clear_mask, uint32_t set_mask)
{
    uint32_t value = address;
    esp_eth_phy_reg_rw_data_t reg = {.reg_addr = 0x1e, .reg_value_p = &value};
    ESP_RETURN_ON_ERROR(esp_eth_ioctl(eth, ETH_CMD_WRITE_PHY_REG, &reg), TAG, "select PHY register");
    reg.reg_addr = 0x1f;
    ESP_RETURN_ON_ERROR(esp_eth_ioctl(eth, ETH_CMD_READ_PHY_REG, &reg), TAG, "read PHY register");
    value = (value & ~clear_mask) | set_mask;
    return esp_eth_ioctl(eth, ETH_CMD_WRITE_PHY_REG, &reg);
}

static void log_ethernet_address(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    const ip_event_got_ip_t *event = data;
    ESP_LOGI(TAG, "Ethernet maintenance: http://" IPSTR "/", IP2STR(&event->ip_info.ip));
}

esp_err_t espanfd_ethernet_start(void)
{
    esp_err_t ret = ESP_ERR_NO_MEM;
    esp_eth_handle_t handle = NULL;
    esp_netif_t *netif = NULL;
    esp_eth_netif_glue_handle_t glue = NULL;
    eth_mac_config_t mac_cfg = ETH_MAC_DEFAULT_CONFIG();
    eth_phy_config_t phy_cfg = ETH_PHY_DEFAULT_CONFIG();
    phy_cfg.phy_addr = ESP_ETH_PHY_ADDR_AUTO;
    phy_cfg.reset_gpio_num = 7;

    eth_esp32_emac_config_t emac_cfg = ETH_ESP32_EMAC_DEFAULT_CONFIG();
    emac_cfg.interface = EMAC_DATA_INTERFACE_RGMII;
    emac_cfg.smi_gpio.mdc_num = 5;
    emac_cfg.smi_gpio.mdio_num = 6;
    emac_cfg.clock_config.rgmii.clock_rx_gpio = 14;
    emac_cfg.clock_config.rgmii.clock_tx_gpio = 13;
    emac_cfg.clock_config.rgmii.clock_phy_ref_gpio = -1;
    emac_cfg.emac_dataif_gpio.rgmii.tx_ctl_num = 12;
    emac_cfg.emac_dataif_gpio.rgmii.txd0_num = 8;
    emac_cfg.emac_dataif_gpio.rgmii.txd1_num = 9;
    emac_cfg.emac_dataif_gpio.rgmii.txd2_num = 10;
    emac_cfg.emac_dataif_gpio.rgmii.txd3_num = 11;
    emac_cfg.emac_dataif_gpio.rgmii.rx_ctl_num = 15;
    emac_cfg.emac_dataif_gpio.rgmii.rxd0_num = 19;
    emac_cfg.emac_dataif_gpio.rgmii.rxd1_num = 18;
    emac_cfg.emac_dataif_gpio.rgmii.rxd2_num = 17;
    emac_cfg.emac_dataif_gpio.rgmii.rxd3_num = 16;

    esp_eth_mac_t *mac = esp_eth_mac_new_esp32(&emac_cfg, &mac_cfg);
    esp_eth_phy_t *phy = esp_eth_phy_new_generic(&phy_cfg);
    ESP_GOTO_ON_FALSE(mac && phy, ESP_ERR_NO_MEM, fail, TAG, "allocate MAC/PHY");
    esp_eth_config_t driver_cfg = ETH_DEFAULT_CONFIG(mac, phy);
    ESP_GOTO_ON_ERROR(esp_eth_driver_install(&driver_cfg, &handle), fail, TAG, "install driver");
    // YT8531 RGMII RX and TX delays from the ESP-IDF Ethernet Basic example.
    ESP_GOTO_ON_ERROR(update_phy_register(handle, 0xa001, 0, 1U << 8), fail, TAG, "set RX delay");
    ESP_GOTO_ON_ERROR(update_phy_register(handle, 0xa003, 0xff, 0xdd), fail, TAG, "set TX delay");
    bool autoneg = true;
    ESP_GOTO_ON_ERROR(esp_eth_ioctl(handle, ETH_CMD_S_AUTONEGO, &autoneg), fail, TAG, "enable auto-negotiation");

    esp_netif_config_t netif_cfg = ESP_NETIF_DEFAULT_ETH();
    netif = esp_netif_new(&netif_cfg);
    glue = esp_eth_new_netif_glue(handle);
    ESP_GOTO_ON_FALSE(netif && glue, ESP_ERR_NO_MEM, fail, TAG, "allocate Ethernet netif");
    ESP_GOTO_ON_ERROR(esp_netif_attach(netif, glue), fail, TAG, "attach Ethernet netif");
    ESP_GOTO_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP,
                                                log_ethernet_address, NULL), fail, TAG, "register DHCP event");
    ret = esp_eth_start(handle);
    if (ret != ESP_OK) {
        esp_event_handler_unregister(IP_EVENT, IP_EVENT_ETH_GOT_IP, log_ethernet_address);
        goto fail;
    }
    ESP_LOGI(TAG, "YT8531 RGMII Ethernet started, waiting for DHCP");
    return ESP_OK;

fail:
    if (glue) {
        esp_eth_del_netif_glue(glue);
    }
    if (netif) {
        esp_netif_destroy(netif);
    }
    if (handle) {
        esp_eth_driver_uninstall(handle);
    }
    if (phy) {
        phy->del(phy);
    }
    if (mac) {
        mac->del(mac);
    }
    return ret;
}
