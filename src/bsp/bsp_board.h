#ifndef BSP_BOARD_H_
#define BSP_BOARD_H_

#include <stdbool.h>

typedef enum
{
    BSP_LED1 = 0, /* P405, 高电平点亮 */
    BSP_LED2 = 1, /* P404, 高电平点亮 */
    BSP_LED3 = 2, /* P002, 高电平点亮 */
    BSP_LED_COUNT
} bsp_led_t;

typedef enum
{
    BSP_KEY_SW1 = 0, /* P005, 低电平有效（按下接地） */
    BSP_KEY_SW2 = 1, /* P006, 低电平有效（按下接地） */
    BSP_KEY_COUNT
} bsp_key_t;

void bsp_board_init(void);
void bsp_led_set(bsp_led_t led, bool on);
void bsp_led_toggle(bsp_led_t led);
bool bsp_key_is_pressed(bsp_key_t key);

#endif /* BSP_BOARD_H_ */
