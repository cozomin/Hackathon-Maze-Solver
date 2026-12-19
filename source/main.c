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
#include "fsl_gpio.h"
#include <stdint.h>
#include <stdbool.h>

/* ==========================================================
   UTILITARE
   ========================================================== */
#ifndef SystemCoreClock
extern uint32_t SystemCoreClock;
#endif

static inline void delay_ms_blocking(uint32_t ms) {
    SDK_DelayAtLeastUs(ms * 1000U, SystemCoreClock);
}

/* ==========================================================
   SENZORI
   ========================================================== */
static inline uint8_t raw_S10(void) { return GPIO_PinRead(BOARD_INITPINS_S10_GPIO, BOARD_INITPINS_S10_GPIO_PIN); }
static inline uint8_t raw_S11(void) { return GPIO_PinRead(BOARD_INITPINS_S11_GPIO, BOARD_INITPINS_S11_GPIO_PIN); }
static inline uint8_t raw_S12(void) { return GPIO_PinRead(BOARD_INITPINS_S12_GPIO, BOARD_INITPINS_S12_GPIO_PIN); }
static inline uint8_t raw_S13(void) { return GPIO_PinRead(BOARD_INITPINS_S13_GPIO, BOARD_INITPINS_S13_GPIO_PIN); }
static inline uint8_t raw_S14(void) { return GPIO_PinRead(BOARD_INITPINS_S14_GPIO, BOARD_INITPINS_S14_GPIO_PIN); }
static inline uint8_t raw_S15(void) { return GPIO_PinRead(BOARD_INITPINS_S15_GPIO, BOARD_INITPINS_S15_GPIO_PIN); }
static inline uint8_t raw_S16(void) { return GPIO_PinRead(BOARD_INITPINS_S16_GPIO, BOARD_INITPINS_S16_GPIO_PIN); }
static inline uint8_t raw_S17(void) { return GPIO_PinRead(BOARD_INITPINS_S17_GPIO, BOARD_INITPINS_S17_GPIO_PIN); }

uint8_t read_sensors() {
	uint8_t sensors = 0;
	if (raw_S10()) sensors |= (1 << 0);
	if (raw_S11()) sensors |= (1 << 1);
	if (raw_S12()) sensors |= (1 << 2);
	if (raw_S13()) sensors |= (1 << 3);
	if (raw_S14()) sensors |= (1 << 4);
	if (raw_S15()) sensors |= (1 << 5);

	//always high - broken
	if (raw_S16()) sensors |= (1 << 6);
	if (raw_S17()) sensors |= (1 << 7);
	return sensors;
}

void binprintf(uint8_t v)
{
    uint8_t mask=1<<((sizeof(uint8_t)<<3)-1);
    mask >>= 2;
    while(mask) {
    	PRINTF("%d", (v&mask ? 1 : 0));
        mask >>= 1;
    }
    PRINTF(" ");
}

// ==== CONSTANTS ====

int target_speed = 50;

// PID Constants
float Kp = 1;  // Steering power
float Kd = 1.6;  // Anti-wobble
int last_error = 0;


int get_line_error(uint8_t sensors) {
    int weights[] = {-80, -40, -5, 5, 40, 80};
    long sum_weights = 0;
    int active_count = 0;

    //only go up to 6, last two are broken

    uint8_t mask=1<<((sizeof(uint8_t)<<3)-1);
    mask >>= 2; // first two bits are irrelevant, skip them
    int i=0;
    while(mask) {
    	if( sensors & mask ){
    		sum_weights += weights[i];
    		active_count++;
//    		PRINTF("added %d\n", weights[i]);
    	}
    	i++;
        mask >>= 1;
    }
    // PRINTF("absErr: %d, act_cnt: %d; ", sum_weights, active_count);

    if (active_count == 0) return last_error;
    return (int)(sum_weights / active_count);
}

int main(void) {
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

    delay_ms_blocking(100);

    while (1) {
        uint8_t sensor_data = read_sensors();
        int speedL;
        int speedR;

        // calculate Error
        int error = get_line_error(sensor_data);

        int P = error;
        //TODO: sa se raporteze la rata de esantionare
        int D = error - last_error;
        last_error = error;

        // 2. Calculate Symmetrical Steering
        // OBS! Steering is negative for left, pozitive for right
        int steering = (int)((Kp * P) + (Kd * D));
        int boost = 0;

        // Boosting / braking
//        if((error < 20 && error >= 0) || (error > 20 && error <= 0)) {
//        	boost = 10;
//        }
//        else if((error > 40) || (error < -40)) {
//        	boost = -25;
//        	HbridgeBrake(&g_hbridge);
//        }


        // DEBUG PRINTS
//        binprintf(sensor_data);
       PRINTF("error: %d\n", error);

        // 3. Apply the Additive Offset + Steering
        // Left motor is negative to go forward
        speedL = -( target_speed - steering + boost );

        // Right motor gets the target speed + the offset addition
        speedR = -( target_speed + steering + boost );


        // drive Motors
        HbridgeSpeed(&g_hbridge, speedL, speedR);

        // ~200Hz loop
        delay_ms_blocking(5);


    }
}
