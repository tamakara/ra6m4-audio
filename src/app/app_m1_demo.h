#ifndef APP_M1_DEMO_H_
#define APP_M1_DEMO_H_

/**
 * @brief 启动 M1 跨平台验证演示（时钟核验 + 串口日志 + LED 心跳 + 双按键并发扫描）
 * @note  该函数在 app_main_thread 中运行，不会返回
 */
void app_m1_demo_run(void);

#endif /* APP_M1_DEMO_H_ */
