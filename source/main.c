#include "fsl_device_registers.h"
#include "fsl_debug_console.h"
#include "board.h"
#include "app.h"
#include "fsl_pwm.h"
#include "peripherals.h"
#include "pin_mux.h"
#include "hbridge.h"
#include "fsl_common.h"
#include "Config.h"
#include "fsl_gpio.h"    // pentru GPIO_PinRead
#include <stdint.h>
#include <stdbool.h>


#define DEBUG_LF 1

/* ==========================================================
   UTILITARE
   ========================================================== */

#ifndef SystemCoreClock
extern uint32_t SystemCoreClock;
#endif

static inline void delay_us_blocking(uint32_t us)
{
    // Dacă SDK are funcție de delay, folosește-o pentru precizie:
    SDK_DelayAtLeastUs(us, SystemCoreClock);
}

static inline void delay_ms_blocking(uint32_t ms)
{
    SDK_DelayAtLeastUs(ms * 1000U, SystemCoreClock);
}

/* ==========================================================
   SENZORI — definește citirile S10…S17
   ========================================================== */

// Citește direct pinii declarați în pin_mux.h (BOARD_INITPINS_Sx_GPIO/_PIN)
static inline uint8_t raw_S10(void) { return GPIO_PinRead(BOARD_INITPINS_S10_GPIO, BOARD_INITPINS_S10_GPIO_PIN); }
static inline uint8_t raw_S11(void) { return GPIO_PinRead(BOARD_INITPINS_S11_GPIO, BOARD_INITPINS_S11_GPIO_PIN); }
static inline uint8_t raw_S12(void) { return GPIO_PinRead(BOARD_INITPINS_S12_GPIO, BOARD_INITPINS_S12_GPIO_PIN); }
static inline uint8_t raw_S13(void) { return GPIO_PinRead(BOARD_INITPINS_S13_GPIO, BOARD_INITPINS_S13_GPIO_PIN); }
static inline uint8_t raw_S14(void) { return GPIO_PinRead(BOARD_INITPINS_S14_GPIO, BOARD_INITPINS_S14_GPIO_PIN); }
static inline uint8_t raw_S15(void) { return GPIO_PinRead(BOARD_INITPINS_S15_GPIO, BOARD_INITPINS_S15_GPIO_PIN); }
static inline uint8_t raw_S16(void) { return GPIO_PinRead(BOARD_INITPINS_S16_GPIO, BOARD_INITPINS_S16_GPIO_PIN); }
static inline uint8_t raw_S17(void) { return GPIO_PinRead(BOARD_INITPINS_S17_GPIO, BOARD_INITPINS_S17_GPIO_PIN); }



uint8_t read_sensors(){
	uint8_t sensors = 0;
	if (raw_S10()) sensors |= (1 << 0);
	if (raw_S11()) sensors |= (1 << 1);
	if (raw_S12()) sensors |= (1 << 2);
	if (raw_S13()) sensors |= (1 << 3);
	if (raw_S14()) sensors |= (1 << 4);
	if (raw_S15()) sensors |= (1 << 5);
	if (raw_S16()) sensors |= (1 << 6);
	if (raw_S17()) sensors |= (1 << 7);

	return sensors;
}

void binprintf(uint8_t v)
{
    uint8_t mask=1<<((sizeof(uint8_t)<<3)-1);
    while(mask) {
    	PRINTF("%d", (v&mask ? 1 : 0));
        mask >>= 1;
    }
}

/* ==========================================================
   MAIN
   ========================================================== */

int main(void)
{
    BOARD_InitHardware();
    BOARD_InitBootPins();
    BOARD_InitBootPeripherals();

    HbridgeInit(&g_hbridge,
                CTIMER0_PERIPHERAL,
                CTIMER0_PWM_PERIOD_CH,
                CTIMER0_PWM_1_CHANNEL,
                CTIMER0_PWM_2_CHANNEL,
                GPIO0, 24U,
                GPIO0, 27U);

    // Warm-up mic pentru stabilizare
    delay_ms_blocking(100);

#if DEBUG_LF
    PRINTF("Line Follower start\r\n");
#endif

    int16_t speedL = 20;
    int16_t speedR = 20;

    while (1)
    {
    	//controlul motoarelor
		HbridgeSpeed(&g_hbridge, speedL, speedR);

		//franarea motoarelor
//		HbridgeBrake(&g_hbridge);

#if DEBUG_LF
        PRINTF("S=");
        binprintf(read_sensors());
        PRINTF("\r\n");
#endif

        // ~200 Hz ciclu de control
        delay_ms_blocking(5);
    }
}
