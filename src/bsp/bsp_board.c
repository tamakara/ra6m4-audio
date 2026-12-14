#include "bsp/bsp_board.h"

#include "common_data.h"

static const bsp_io_port_pin_t s_led_pins[BSP_LED_COUNT] =
{
    [BSP_LED1] = LED1,
    [BSP_LED2] = LED2,
    [BSP_LED3] = LED3,
};

static const bsp_io_port_pin_t s_key_pins[BSP_KEY_COUNT] =
{
    [BSP_KEY_SW1] = SW1,
    [BSP_KEY_SW2] = SW2,
};

static bool s_led_state[BSP_LED_COUNT] = {false, false, false};

void bsp_board_init(void)
{
    for (uint32_t i = 0U; i < (uint32_t) BSP_LED_COUNT; i++)
    {
        bsp_led_set((bsp_led_t) i, false);
    }
}

void bsp_led_set(bsp_led_t led, bool on)
{
    if ((uint32_t) led >= (uint32_t) BSP_LED_COUNT)
    {
        return;
    }

    bsp_io_level_t level = on ? BSP_IO_LEVEL_HIGH : BSP_IO_LEVEL_LOW;
    (void) g_ioport.p_api->pinWrite(g_ioport.p_ctrl, s_led_pins[led], level);
    s_led_state[led] = on;
}

void bsp_led_toggle(bsp_led_t led)
{
    if ((uint32_t) led >= (uint32_t) BSP_LED_COUNT)
    {
        return;
    }

    bsp_led_set(led, !s_led_state[led]);
}

bool bsp_key_is_pressed(bsp_key_t key)
{
    if ((uint32_t) key >= (uint32_t) BSP_KEY_COUNT)
    {
        return false;
    }

    bsp_io_level_t level = BSP_IO_LEVEL_HIGH;
    (void) g_ioport.p_api->pinRead(g_ioport.p_ctrl, s_key_pins[key], &level);
    return (BSP_IO_LEVEL_LOW == level);
}
