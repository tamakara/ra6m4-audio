/* generated vector source file - do not edit */
        #include "bsp_api.h"
        /* Do not build these data structures if no interrupts are currently allocated because IAR will have build errors. */
        #if VECTOR_DATA_IRQ_COUNT > 0
        BSP_DONT_REMOVE const fsp_vector_t g_vector_table[BSP_ICU_VECTOR_NUM_ENTRIES] BSP_PLACE_IN_SECTION(BSP_SECTION_APPLICATION_VECTORS) =
        {
                        [0] = sci_uart_rxi_isr, /* SCI9 RXI (Receive data full) */
            [1] = sci_uart_txi_isr, /* SCI9 TXI (Transmit data empty) */
            [2] = sci_uart_tei_isr, /* SCI9 TEI (Transmit end) */
            [3] = sci_uart_eri_isr, /* SCI9 ERI (Receive error) */
            [4] = can_error_isr, /* CAN0 ERROR (Error interrupt) */
            [5] = can_rx_isr, /* CAN0 MAILBOX RX (Reception complete interrupt) */
            [6] = can_tx_isr, /* CAN0 MAILBOX TX (Transmission complete interrupt) */
            [7] = can_rx_isr, /* CAN0 FIFO RX (Receive FIFO interrupt) */
            [8] = can_tx_isr, /* CAN0 FIFO TX (Transmit FIFO interrupt) */
            [9] = r_icu_isr, /* ICU IRQ10 (External pin interrupt 10) */
            [10] = r_icu_isr, /* ICU IRQ1 (External pin interrupt 1) */
            [11] = rtc_alarm_periodic_isr, /* RTC ALARM (Alarm interrupt) */
            [12] = rtc_carry_isr, /* RTC CARRY (Carry interrupt) */
            [13] = ssi_txi_isr, /* SSI0 TXI (Transmit data empty) */
            [14] = ssi_rxi_isr, /* SSI0 RXI (Receive data full) */
            [15] = ssi_int_isr, /* SSI0 INT (Error interrupt) */
        };
        #if BSP_FEATURE_ICU_HAS_IELSR
        const bsp_interrupt_event_t g_interrupt_event_link_select[BSP_ICU_VECTOR_NUM_ENTRIES] =
        {
            [0] = BSP_PRV_VECT_ENUM(EVENT_SCI9_RXI,GROUP0), /* SCI9 RXI (Receive data full) */
            [1] = BSP_PRV_VECT_ENUM(EVENT_SCI9_TXI,GROUP1), /* SCI9 TXI (Transmit data empty) */
            [2] = BSP_PRV_VECT_ENUM(EVENT_SCI9_TEI,GROUP2), /* SCI9 TEI (Transmit end) */
            [3] = BSP_PRV_VECT_ENUM(EVENT_SCI9_ERI,GROUP3), /* SCI9 ERI (Receive error) */
            [4] = BSP_PRV_VECT_ENUM(EVENT_CAN0_ERROR,GROUP4), /* CAN0 ERROR (Error interrupt) */
            [5] = BSP_PRV_VECT_ENUM(EVENT_CAN0_MAILBOX_RX,GROUP5), /* CAN0 MAILBOX RX (Reception complete interrupt) */
            [6] = BSP_PRV_VECT_ENUM(EVENT_CAN0_MAILBOX_TX,GROUP6), /* CAN0 MAILBOX TX (Transmission complete interrupt) */
            [7] = BSP_PRV_VECT_ENUM(EVENT_CAN0_FIFO_RX,GROUP7), /* CAN0 FIFO RX (Receive FIFO interrupt) */
            [8] = BSP_PRV_VECT_ENUM(EVENT_CAN0_FIFO_TX,GROUP0), /* CAN0 FIFO TX (Transmit FIFO interrupt) */
            [9] = BSP_PRV_VECT_ENUM(EVENT_ICU_IRQ10,GROUP1), /* ICU IRQ10 (External pin interrupt 10) */
            [10] = BSP_PRV_VECT_ENUM(EVENT_ICU_IRQ1,GROUP2), /* ICU IRQ1 (External pin interrupt 1) */
            [11] = BSP_PRV_VECT_ENUM(EVENT_RTC_ALARM,GROUP3), /* RTC ALARM (Alarm interrupt) */
            [12] = BSP_PRV_VECT_ENUM(EVENT_RTC_CARRY,GROUP4), /* RTC CARRY (Carry interrupt) */
            [13] = BSP_PRV_VECT_ENUM(EVENT_SSI0_TXI,GROUP5), /* SSI0 TXI (Transmit data empty) */
            [14] = BSP_PRV_VECT_ENUM(EVENT_SSI0_RXI,GROUP6), /* SSI0 RXI (Receive data full) */
            [15] = BSP_PRV_VECT_ENUM(EVENT_SSI0_INT,GROUP7), /* SSI0 INT (Error interrupt) */
        };
        #endif
        #endif
