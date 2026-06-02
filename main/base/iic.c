#include "iic.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>

#ifndef I2C_MASTER_FREQ_HZ
#define I2C_MASTER_FREQ_HZ 400000
#endif

#ifndef I2C_MASTER_TIMEOUT_MS
#define I2C_MASTER_TIMEOUT_MS 100
#endif

/* 兼容你现在的总线定义方式：
 * iic_bus_t 里虽然字段名是 sda_pin/scl_pin，
 * 但你在 cst816.c 里写的是 GPIO 号（4/5）。
 */
static inline gpio_num_t _bus_sda(const iic_bus_t *bus)
{
    return (gpio_num_t)bus->sda_pin;
}

static inline gpio_num_t _bus_scl(const iic_bus_t *bus)
{
    return (gpio_num_t)bus->scl_pin;
}

esp_err_t IICInit(iic_bus_t *bus)
{
    if (bus == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    i2c_config_t conf = {
        .mode = I2C_MODE_MASTER,
        .sda_io_num = _bus_sda(bus),
        .scl_io_num = _bus_scl(bus),
        .sda_pullup_en = GPIO_PULLUP_ENABLE,
        .scl_pullup_en = GPIO_PULLUP_ENABLE,
        .master.clk_speed = I2C_MASTER_FREQ_HZ,
#if ESP_IDF_VERSION_MAJOR >= 5
        .clk_flags = 0,
#endif
    };

    esp_err_t ret = i2c_param_config(I2C_NUM_0, &conf);
    if (ret != ESP_OK) {
        return ret;
    }

    ret = i2c_driver_install(I2C_NUM_0, I2C_MODE_MASTER, 0, 0, 0);
    if (ret == ESP_ERR_INVALID_STATE) {
        /* 已安装过时，认为可继续使用 */
        return ESP_OK;
    }

    return ret;
}

uint8_t IIC_Read_One_Byte(iic_bus_t *bus, uint8_t dev_addr, uint8_t reg_addr)
{
    uint8_t data = 0;
    if (IIC_Read_Multi_Byte(bus, dev_addr, reg_addr, 1, &data) != ESP_OK) {
        return 0;
    }
    return data;
}

esp_err_t IIC_Read_Multi_Byte(iic_bus_t *bus, uint8_t dev_addr, uint8_t reg_addr,
                              uint8_t len, uint8_t *data)
{
    if (bus == NULL || data == NULL || len == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t ret;

    ret = i2c_master_write_read_device(
        I2C_NUM_0,
        dev_addr,
        &reg_addr,
        1,
        data,
        len,
        pdMS_TO_TICKS(I2C_MASTER_TIMEOUT_MS)
    );

    return ret;
}

esp_err_t IIC_Write_One_Byte(iic_bus_t *bus, uint8_t dev_addr, uint8_t reg_addr,
                             uint8_t data)
{
    if (bus == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t buf[2];
    buf[0] = reg_addr;
    buf[1] = data;

    return i2c_master_write_to_device(
        I2C_NUM_0,
        dev_addr,
        buf,
        sizeof(buf),
        pdMS_TO_TICKS(I2C_MASTER_TIMEOUT_MS)
    );
}