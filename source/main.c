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
#include "clock_config.h"
#include "fsl_ctimer.h"

/* ==========================================================
   UTILITARE
   ========================================================== */
#ifndef SystemCoreClock
extern uint32_t SystemCoreClock;
#endif

#define DEBUG 1

// in ms
#define CTIMER_TARGET_FREQ_HZ 1000000U
#define FOLLOW_COOLDOWN 300 
#define PRE_TURN_TIME 200


#define CHECK_BIT(var, pos) ((var) & (1 << (pos)))

static inline void delay_ms_blocking(uint32_t ms)
{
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

// === TIMER ===
static uint32_t ctimer_tick_hz = 0U;

static bool timer_init(void)
{
    ctimer_config_t config;
    uint32_t ctimer_clock_hz;
    uint32_t prescale_divider;

    CTIMER_GetDefaultConfig(&config);

    ctimer_clock_hz = CLOCK_GetCTimerClkFreq(1U);
    if (ctimer_clock_hz == 0U)
    {
        return false;
    }

    /* The counter should run as close as possible to 1 MHz. */
    prescale_divider =
        (ctimer_clock_hz + (CTIMER_TARGET_FREQ_HZ / 2U)) /
        CTIMER_TARGET_FREQ_HZ;
    if (prescale_divider == 0U)
    {
        prescale_divider = 1U;
    }

    config.prescale = prescale_divider - 1U;
    ctimer_tick_hz = ctimer_clock_hz / prescale_divider;

    CTIMER_Init(CTIMER1, &config);
    CTIMER_Reset(CTIMER1);
    CTIMER_StartTimer(CTIMER1);

    return true;
}

/* Microsecond counter extended in software across CTIMER1 rollovers. */
static inline uint32_t micros(void)
{
    static uint32_t last_tc = 0U;
    static uint32_t us_accum = 0U;
    static uint32_t rem_ticks = 0U;
    uint32_t current_tc;
    uint32_t elapsed_ticks;
    uint64_t scaled_ticks;

    if (ctimer_tick_hz == 0U)
    {
        return 0U;
    }

    current_tc = CTIMER1->TC;
    elapsed_ticks = current_tc - last_tc;
    last_tc = current_tc;

    scaled_ticks = (uint64_t)elapsed_ticks * 1000000ULL + rem_ticks;
    us_accum += (uint32_t)(scaled_ticks / ctimer_tick_hz);
    rem_ticks = (uint32_t)(scaled_ticks % ctimer_tick_hz);

    return us_accum;
}

/* Millisecond counter; unsigned subtraction handles one hardware rollover. */
static inline uint32_t millis(void)
{
    static uint32_t last_tc = 0U;
    static uint32_t ms_accum = 0U;
    static uint32_t rem_ticks = 0U;
    uint32_t current_tc;
    uint32_t elapsed_ticks;
    uint64_t scaled_ticks;

    if (ctimer_tick_hz == 0U)
    {
        return 0U;
    }

    current_tc = CTIMER1->TC;
    elapsed_ticks = current_tc - last_tc;
    last_tc = current_tc;

    scaled_ticks = (uint64_t)elapsed_ticks * 1000ULL + rem_ticks;
    ms_accum += (uint32_t)(scaled_ticks / ctimer_tick_hz);
    rem_ticks = (uint32_t)(scaled_ticks % ctimer_tick_hz);

    return ms_accum;
}


// === SENSOR FUNCTIONS ===

uint8_t read_sensors()
{
    uint8_t sensors = 0;
    if (raw_S10())
        sensors |= (1 << 0);
    if (raw_S11())
        sensors |= (1 << 1);
    if (raw_S12())
        sensors |= (1 << 2);
    if (raw_S13())
        sensors |= (1 << 3);
    if (raw_S14())
        sensors |= (1 << 4);
    if (raw_S15())
        sensors |= (1 << 5);

    // always high - broken
    if (raw_S16())
        sensors |= (1 << 6);
    if (raw_S17())
        sensors |= (1 << 7);
    return sensors;
}

void binprintf(uint8_t v)
{
    uint8_t mask = 1 << ((sizeof(uint8_t) << 3) - 1);
    mask >>= 2;
    while (mask)
    {
        PRINTF("%d", (v & mask ? 1 : 0));
        mask >>= 1;
    }
    PRINTF(" ");
}

// ==== CONSTANTS ====

int base_speed = 30;

// PID Constants
float Kp = 1;   // Steering power
float Kd = 1.6; // Anti-wobble
int error, last_error = 0;

// === VARIABLES ===

uint8_t sensor_data, prev_sensor_data = 0;
int speedL = 0;
int speedR = 0;
bool RIGHT_FIRST = 1;
uint32_t lastStateTime = 0;
uint32_t now = 0;

int get_line_error(uint8_t sensors)
{
    int weights[] = {-50, -20, -5, 5, 20, 50};
    long sum_weights = 0;
    int active_count = 0;

    // only go up to 6, last two are broken

    uint8_t mask = 1 << ((sizeof(uint8_t) << 3) - 1);
    mask >>= 2; // first two bits are irrelevant, skip them
    int i = 0;
    while (mask)
    {
        if (sensors & mask)
        {
            sum_weights += weights[i];
            active_count++;
            //    		PRINTF("added %d\n", weights[i]);
        }
        i++;
        mask >>= 1;
    }
    // PRINTF("absErr: %d, act_cnt: %d; ", sum_weights, active_count);

    if (active_count == 0)
        return last_error;
    return (int)(sum_weights / active_count);
}

void pidDrive()
{
    error = get_line_error(sensor_data);

    int P = error;
    // TODO: sa se raporteze la rata de esantionare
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

    // 3. Apply the Additive Offset + Steering
    // Left motor is negative to go forward
    speedL = -(base_speed - steering + boost);

    // Right motor gets the target speed + the offset addition
    speedR = -(base_speed + steering + boost);
}

// === MAZE LOGIC ===

typedef enum
{
    FORWARD,
    PRE_TURN,
    MID_TURN,
    TURN,
    BRAKE,
    STOP
} States;

typedef enum
{
    LEFT,
    RIGHT,
    REVERSE
} Direction;

typedef enum
{
    EMPTY,
    LINE,
    JUNCTION
} Detection;

States curState = FORWARD;
Detection prevDetection = LINE, curDetection;
Direction direction;

Detection detect_track(uint8_t sensors)
{
    int active_count = 0;

    // check number of active sensor readings
    uint8_t mask = 1 << ((sizeof(uint8_t) << 3) - 1);
    mask >>= 2; // first two bits are irrelevant, skip them
    int i = 0;
    while (mask)
    {
        if (sensors & mask)
        {
            active_count++;
        }
        mask >>= 1;
    }

    if (active_count == 0)
        return EMPTY;
    if (active_count >= 4)
        return JUNCTION;
    return LINE;
}

Direction set_direction(uint8_t sensors)
{
    if (CHECK_BIT(sensors, 0) && CHECK_BIT(sensors, 1)) // xxxx11 - Right Junction
    {
        if (CHECK_BIT(sensors, 4) && CHECK_BIT(sensors, 5)) // 11xx11 - T-junction
        {
            return RIGHT_FIRST ? RIGHT : LEFT;
        }
        return RIGHT;
    }
    return LEFT;
}

void setEngine(Direction dir)
{
    if (dir == LEFT || dir == REVERSE)
    {
        speedL = 2 * base_speed;
        speedR = -base_speed;
    }
    else
    {
        speedL = -base_speed;
        speedR = 2 * base_speed;
    }
}

void updateState()
{
    switch (curState)
    {
    case FORWARD:
        //cooldown for changing state
        if( now - lastStateTime < FOLLOW_COOLDOWN){
            break;
        }
        if (prevDetection == JUNCTION && curDetection != JUNCTION)
        {
            direction = set_direction(prev_sensor_data);
            curState = PRE_TURN;
            lastStateTime = now;
        }
        else if (curDetection == EMPTY)
        {
            direction = REVERSE;
            curState = TURN;
        }
        break;
    case PRE_TURN:
        if( now - lastStateTime >= PRE_TURN_TIME){
            curState = MID_TURN;
        }
        break;
    case MID_TURN:
        // wait until robot leaves the line
        if ((prevDetection == JUNCTION || prevDetection == LINE) && curDetection == EMPTY)
        {
            curState = TURN;
        }
        break;
    case TURN:
        if ( (sensor_data & 0b00001100) ==  0b00001100)
        {
            lastStateTime = now;
            curState = FORWARD;
        }

    default:
        break;
    }
}

void stateAction()
{
    switch (curState)
    {
    case FORWARD:
    case PRE_TURN:
        pidDrive();
        break;

    case MID_TURN:
    case TURN:
        setEngine(direction);
        break;

    default:
        break;
    }
}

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

    timer_init();

    delay_ms_blocking(100);

    while (1)
    {

        now = millis();
        // READINGS
        prev_sensor_data = sensor_data;
        sensor_data = read_sensors();
        prevDetection = curDetection;
        curDetection = detect_track(sensor_data);

        updateState();
        stateAction();

        // DEBUG PRINTS
        if (DEBUG)
        {
            PRINTF("error: %d; nw: %d, dif: %d ", error, now-lastStateTime);
            PRINTF("detect:%d \n", curDetection);
        }

        // drive Motors
        HbridgeSpeed(&g_hbridge, speedL, speedR);

        // ~200Hz loop
        delay_ms_blocking(5);
    }
}
