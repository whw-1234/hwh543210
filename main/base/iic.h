#ifndef __IIC_H__
#define __IIC_H__

#include <stdint.h>
#include "driver/i2c.h"
#include "esp_err.h"

typedef struct
{
    i2c_port_t sda_pin;
    i2c_port_t scl_pin;
} iic_bus_t;

/* 这里按你原代码的写法保留结构体字段名语义，
 * 但为了能真正工作，下面会在实现里把它当 GPIO 号使用。
 * 如果你愿意，也可以把上面两个字段类型改成 gpio_num_t。
 */

esp_err_t IICInit(iic_bus_t *bus);

uint8_t IIC_Read_One_Byte(iic_bus_t *bus, uint8_t dev_addr, uint8_t reg_addr);
esp_err_t IIC_Read_Multi_Byte(iic_bus_t *bus, uint8_t dev_addr, uint8_t reg_addr,
                              uint8_t len, uint8_t *data);
esp_err_t IIC_Write_One_Byte(iic_bus_t *bus, uint8_t dev_addr, uint8_t reg_addr,
                             uint8_t data);

#endif