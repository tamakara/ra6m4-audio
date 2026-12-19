#ifndef APP_MAIN_H_
#define APP_MAIN_H_

/**
 * @brief 应用层主入口（板级与日志初始化、系统自检信息打印及业务任务调度）
 * @note  在 app_main_thread 中运行，不会返回
 */
void app_main_run(void);

#endif /* APP_MAIN_H_ */
