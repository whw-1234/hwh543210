#ifndef __TOUCH_H
#define __TOUCH_H

#include "stdint.h"
#include "driver/gpio.h"

/* CST816 设备引脚定义 */
#define TOUCH_RST_PIN    GPIO_NUM_10    // 复位引脚
#define TOUCH_INT_PIN    GPIO_NUM_11    // 中断引脚

#define I2C0_Port I2C_NUM_0 // I2C端口，-1为自动选择
#define I2C0_SDA_PIN        GPIO_NUM_12
#define I2C0_SCL_PIN        GPIO_NUM_13

/* 函数宏定义 */
#define TOUCH_RST_0      gpio_set_level(TOUCH_RST_PIN,0)
#define TOUCH_RST_1      gpio_set_level(TOUCH_RST_PIN,1)

#define Device_Addr 0x15   // 设备I2C地址

/* 寄存器地址定义 */
#define GestureID 0x01         // 手势识别寄存器
#define FingerNum 0x02         // 触摸手指数量寄存器
#define XposH 0x03             // X坐标高位寄存器地址
#define XposL 0x04             // X坐标低位寄存器地址
#define YposH 0x05             // Y坐标高位寄存器地址
#define YposL 0x06             // Y坐标低位寄存器地址
#define ChipID 0xA7            // 芯片唯一ID寄存器地址
#define SleepMode 0xE5         // 睡眠模式控制寄存器
#define MotionMask 0xEC        // 运动相关功能屏蔽寄存器
#define IrqPluseWidth 0xED     // 中断脉冲宽度寄存器
#define NorScanPer 0xEE        // 正常扫描周期寄存器
#define MotionSlAngle 0xEF     // 运动滑动角度寄存器
#define LpAutoWakeTime 0xF4    // 低功耗自动唤醒时间
#define LpScanTH 0xF5          // 低功耗扫描阈值
#define LpScanWin 0xF6         // 低功耗扫描窗口
#define LpScanFreq 0xF7        // 低功耗扫描频率
#define LpScanIdac 0xF8        // 低功耗扫描IDAC
#define AutoSleepTime 0xF9     // 自动进入睡眠时间
#define IrqCtl 0xFA            // 中断控制寄存器
#define AutoReset 0xFB         // 自动复位寄存器
#define LongPressTime 0xFC     // 长按时间寄存器
#define IOCtl 0xFD             // IO控制寄存器
#define DisAutoSleep 0xFE      // 禁止自动睡眠

/* 触摸坐标信息结构体 */
typedef struct
{
    unsigned int X_Pos;
    unsigned int Y_Pos;
} CST816_Info; // 触摸信息结构体

/* 手势ID识别枚举 */
typedef enum
{
    NOGESTURE = 0x00,    // 无手势
    DOWNGLIDE = 0x01,    // 下滑
    UPGLIDE = 0x02,      // 上滑
    LEFTGLIDE = 0x03,    // 左滑
    RIGHTGLIDE = 0x04,   // 右滑
    CLICK = 0x05,        // 单击
    DOUBLECLICK = 0x0B,  // 双击
    LONGPRESS = 0x0C,    // 长按
} GestureID_TypeDef;

/* 运动屏蔽功能选择枚举 */
typedef enum
{
    M_DISABLE = 0x00,    // 不需要任何运动手势
    EnConLR = 0x01,      // 使能左右滑动
    EnConUD = 0x02,      // 使能上下滑动
    EnDClick = 0x03,     // 使能双击
    M_ALLENABLE = 0x07,  // 使能所有运动手势
} MotionMask_TypeDef;

/* 中断触发方式选择枚举 */
typedef enum
{
    OnceWLP = 0x00,      // 单次触发
    EnMotion = 0x10,     // 运动变化触发
    EnChange = 0x20,     // 特定变化触发
    EnTouch = 0x40,      // 触摸事件触发
    EnTest = 0x80,       // 测试中断是否有效
} IrqCtl_TypeDef;

extern CST816_Info CST816_Instance;

/* 触摸初始化相关函数 */
void CST816_GPIO_Init(void);
void CST816_RESET(void);
void CST816_Init(void);

/* 触摸信息获取函数 */
void CST816_Get_XY_AXIS(void);
uint8_t CST816_Get_ChipID(void);
uint8_t CST816_Get_FingerNum(void);

/* I2C读写函数 */
void CST816_IIC_WriteREG(uint8_t addr, uint8_t dat);
uint8_t CST816_IIC_ReadREG(unsigned char addr);

/* 触摸相关参数配置函数 */
void CST816_Config_MotionMask(uint8_t mode);
void CST816_Config_AutoSleepTime(uint8_t time);
void CST816_Config_MotionSlAngle(uint8_t x_right_y_up_angle);
void CST816_Config_NorScanPer(uint8_t Period);
void CST816_Config_IrqPluseWidth(uint8_t Width);
void CST816_Config_LpScanTH(uint8_t TH);
void CST816_Wakeup(void);
void CST816_Sleep(void);

#endif