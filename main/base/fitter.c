#include "fitter.h"
#define SAMPLING_RATE_HZ 100.0f        // 系统采样率：100Hz
#define MEDIAN_WINDOW_SIZE 5           // 中值滤波窗口大小：5个样本

/**
 * 低通滤波器结构体
 * 使用一阶IIR滤波器实现，适用于平滑处理和噪声抑制
 */
typedef struct {
    float prev_output;  // 上一个输出值，用于递归计算
    int initialized;    // 初始化标志位，0=未初始化，1=已初始化
} lowfitter;

/**
 * 高通滤波器结构体
 * 使用一阶IIR滤波器实现，适用于变化检测和直流分量去除
 */
typedef struct {
    float prev_input;   // 上一个输入值，用于计算差值
    float prev_output;  // 上一个输出值，用于递归计算
    int initialized;    // 初始化标志位
} highfitter;

/**
 * 滑动均值滤波器结构体
 * 使用固定窗口大小的移动平均算法，适用于平稳信号的平滑
 */
typedef struct {
    int *buffer;        // 环形缓冲区指针，存储窗口内的数据
    int size;           // 窗口大小（样本数量）
    int index;          // 当前写入位置（环形缓冲区索引）
    int count;          // 已填充的样本数量（≤size）
    double sum;         // 当前窗口内所有数据的和（使用double防止精度丢失）
} moving_average_filter;

/**
 * 中值滤波器结构体
 * 使用排序算法获取窗口内数据的中值，适用于脉冲噪声去除
 */
typedef struct {
    int buffer[MEDIAN_WINDOW_SIZE];  // 固定大小的数据缓冲区
    int count;          // 当前有效数据个数
    int index;          // 环形缓冲区写入位置
} median_filter_t;

/**
 * 初始化滑动均值滤波器
 * @param maf 滤波器结构体指针
 * @param buffer 外部提供的缓冲区
 * @param window_size 窗口大小
 */
void maf_init(moving_average_filter *maf, int *buffer, int window_size) {
    maf->buffer = buffer;
    maf->size = window_size;
    maf->index = 0;
    maf->count = 0;
    maf->sum = 0.0;
}

/**
 * 初始化低通滤波器
 * @param filter 滤波器结构体指针
 */
void lowfitter_init(lowfitter *filter) {
    filter->prev_output = 0.0f;
    filter->initialized = 0;
}

/**
 * 初始化高通滤波器
 * @param filter 滤波器结构体指针
 */
void highfitter_init(highfitter *filter) {
    filter->prev_input = 0.0f;
    filter->prev_output = 0.0f;
    filter->initialized = 0;
}

/**
 * 初始化中值滤波器
 * @param mf 中值滤波器结构体指针
 */
void median_filter_init(median_filter_t *mf) {
    memset(mf->buffer, 0, sizeof(mf->buffer));
    mf->count = 0;
    mf->index = 0;
}

/**
 * 低通滤波器处理函数
 * 使用一阶IIR滤波器：y[n] = α * x[n] + (1-α) * y[n-1]
 * @param filter 滤波器结构体指针
 * @param cutoff_hz 截止频率(Hz)，必须介于0和奈奎斯特频率(SAMPLING_RATE_HZ/2)之间
 * @param input 当前输入样本值
 * @return 滤波后的输出值
 */
float lowfitter_process(lowfitter *filter, float cutoff_hz, int input) {
    // 截止频率有效性检查
    if (cutoff_hz <= 0 || cutoff_hz >= SAMPLING_RATE_HZ / 2.0f) {
        // 截止频率无效，直接返回输入（或可报错）
        return (float)input;
    }
    
    // 计算滤波器系数alpha
    // α = T / (1/ωc + T) = (2πfcT) / (1 + 2πfcT)
    // 其中：T=采样周期，ωc=截止角频率=2πfc
    float T = 1.0f / SAMPLING_RATE_HZ;
    float omega_c = 2.0f * M_PI * cutoff_hz;
    float alpha =  T / (1.0f/omega_c + T);

    // 初始化检查：如果是第一次调用，初始化状态变量
    if (!filter->initialized) {
        filter->prev_output = input;
        filter->initialized = 1;
    }

    // 使用浮点数进行计算以避免精度损失
    float prev_f = (float)filter->prev_output;
    float output_f = alpha * (float)input + (1.0f - alpha) * prev_f;

    // 更新状态：将输出值四舍五入后保存为整数（根据需求可选择保留浮点数）
    filter->prev_output = (int)(output_f + 0.5f);

    return output_f; // 返回浮点数结果以保持精度
}

/**
 * 高通滤波器处理函数
 * 使用一阶IIR滤波器：y[n] = α * y[n-1] + α * (x[n] - x[n-1])
 * @param filter 滤波器结构体指针
 * @param cutoff_hz 截止频率(Hz)，必须介于0和奈奎斯特频率之间
 * @param input 当前输入样本值
 * @return 滤波后的输出值
 */
float highfitter_process(highfitter *filter, float cutoff_hz, int input)
{
    // 截止频率有效性检查
    if(cutoff_hz <= 0 || cutoff_hz >= SAMPLING_RATE_HZ / 2.0f)
    {
        return (float)input;
    }
    
    // 计算滤波器系数alpha（公式与低通滤波器相同）
    float T = 1.0f / SAMPLING_RATE_HZ;
    float omega_c = 2.0f * M_PI * cutoff_hz;
    float alpha = T / (1.0f/omega_c + T);
    
    // 初始化检查
    if (!filter->initialized) {
        filter->prev_input = (float)input;
        filter->prev_output = 0.0f;
        filter->initialized = 1;
        return 0.0f;
    }
    
    // 一阶高通递推公式：y[n] = α * y[n-1] + α * (x[n] - x[n-1])
    float output_f = alpha * filter->prev_output + alpha * ((float)input - filter->prev_input);
    
    // 更新状态变量（注意：这里应该更新状态！）
    filter->prev_input = (float)input;
    filter->prev_output = output_f;
    
    return output_f;
}

/**
 * 滑动均值滤波器处理函数
 * 实时计算固定窗口内数据的算术平均值
 * @param maf 滤波器结构体指针
 * @param new_value 新输入样本值
 * @return 窗口内数据的平均值
 */
float avefiter(moving_average_filter *maf, int new_value)
{
    // 检查窗口是否已填满
    if(maf->count < maf->size)
    {
        // 窗口未满：直接添加新值到缓冲区
        maf->buffer[maf->index] = new_value;
        maf->sum = maf->sum + new_value;
        maf->count++;
    }
    else
    {
        // 窗口已满：替换最旧的数据（先减去旧值，再添加新值）
        maf->sum -= maf->buffer[maf->index];
        maf->buffer[maf->index] = new_value;  // 修正：应该是maf->index而不是index
        maf->sum += new_value;                // 修正：添加缺失的分号
    }
    
    // 更新环形缓冲区索引
    maf->index = (maf->index + 1) % maf->size;
    
    // 计算并返回平均值
    return (float)(maf->sum / (double)maf->count);
}

/**
 * 插入排序算法
 * 用于中值滤波器的排序操作
 * @param arr 待排序数组
 * @param n 数组元素个数
 */
static void insertion_sort(int *arr, int n) {
    for (int i = 1; i < n; i++) {
        int key = arr[i];
        int j = i - 1;
        // 将比key大的元素向后移动
        while (j >= 0 && arr[j] > key) {
            arr[j + 1] = arr[j];
            j--;
        }
        arr[j + 1] = key;
    }
}

/**
 * 中值滤波器处理函数
 * 通过排序获取窗口内数据的中值，有效去除脉冲噪声
 * @param mf 中值滤波器结构体指针
 * @param new_value 新输入样本值
 * @return 窗口内数据的中值
 */
int median_filter_update(median_filter_t *mf, int new_value) {
    // 将新值存入环形缓冲区
    mf->buffer[mf->index] = new_value;
    mf->index = (mf->index + 1) % MEDIAN_WINDOW_SIZE;
    
    // 更新有效数据计数（不超过窗口大小）
    if (mf->count < MEDIAN_WINDOW_SIZE) {
        mf->count++;
    }

    // 拷贝到临时数组进行排序（避免破坏环形缓冲区的原始顺序）
    int temp[MEDIAN_WINDOW_SIZE];
    memcpy(temp, mf->buffer, sizeof(temp));
    insertion_sort(temp, mf->count);

    // 返回中位数（中间位置的元素）
    return temp[mf->count / 2];
}