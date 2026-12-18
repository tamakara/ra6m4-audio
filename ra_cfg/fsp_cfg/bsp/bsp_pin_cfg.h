/* generated configuration header file - do not edit */
#ifndef BSP_PIN_CFG_H_
#define BSP_PIN_CFG_H_
#include "r_ioport.h"

/* Common macro for FSP header files. There is also a corresponding FSP_FOOTER macro at the end of this file. */
FSP_HEADER

#define LED3 (BSP_IO_PORT_00_PIN_02)
#define SW1 (BSP_IO_PORT_00_PIN_05)
#define SW2 (BSP_IO_PORT_00_PIN_06)
#define CAN_WAKE (BSP_IO_PORT_01_PIN_01)
#define AMP_SD_MODE (BSP_IO_PORT_01_PIN_04)
#define CAN_STB (BSP_IO_PORT_01_PIN_05)
#define LED2 (BSP_IO_PORT_04_PIN_04)
#define LED1 (BSP_IO_PORT_04_PIN_05)

extern const ioport_cfg_t g_bsp_pin_cfg; /* R7FA6M4AF3CFP.pincfg */

void BSP_PinConfigSecurityInit();

/* Common macro for FSP header files. There is also a corresponding FSP_HEADER macro at the top of this file. */
FSP_FOOTER
#endif /* BSP_PIN_CFG_H_ */
