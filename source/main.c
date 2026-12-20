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
#include "fsl_port.h"
#include <stdint.h>
#include <stdbool.h>

/* ==========================================================
   UTILITARE
   ========================================================== */
#ifndef SystemCoreClock
extern uint32_t SystemCoreClock;
#endif


#define DEBUG_PRINT 0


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

#define SAMPLING_BOOST 2

// Limita pentru steering (inainte era limitat doar de clamp-ul la +/-100 din HbridgeSpeed)
#define STEERING_MAX         130   // 130 = identic cu originalul (motoarele se taie oricum la +/-100)

// === MAZE TUNING ===
#define EMPTY_CONFIRM          (8 * SAMPLING_BOOST)  // ~40 ms fara linie => capat de drum (inainte: 1 ciclu)
#define JUNCTION_CONFIRM       (3 * SAMPLING_BOOST)  // ~15 ms cu >=4 senzori => intersectie reala
#define JUNCTION_EXIT_CONFIRM  (2 * SAMPLING_BOOST)  // ~10 ms fara junction => am iesit din intersectie
#define POST_TURN_IGNORE      (14 * SAMPLING_BOOST)  // ~100 ms dupa viraj ignoram intersectiile (linia e taiata in unghi)
#define ADVANCE_CYCLES        (20 * SAMPLING_BOOST)  // ~350 ms inaintare (urmarind linia) ca rotile sa ajunga in dreptul
                                   // intersectiei (senzorul e ~15 cm in fata). DE CALIBRAT pe pista:
                                   // daca pivoteaza prea devreme -> mareste, daca trece de intersectie -> micsoreaza
#define PRE_TURN_BRAKE_CYCLES  (20 * SAMPLING_BOOST)  // ~40 ms franare inainte de pivotare, ca sa nu alunece din inertie
#define BRAKE_CYCLES           (10 * SAMPLING_BOOST)  // ~25 ms franare dupa viraj, ca sa nu depaseasca linia
#define TURN_SPEED_FAST       20   // viteza de rotire pana cand un senzor atinge linia (= vechiul base_speed)
#define TURN_SPEED_SLOW       15   // viteza de rotire dupa ce a atins linia, pana ajunge pe senzorii din mijloc
                                   // (daca motoarele nu mai pornesc la valoarea asta, mareste putin)
#define STRAIGHT_CHECK_CYCLES  (5 * SAMPLING_BOOST)   // ultimele N cicluri din ADVANCE: daca S12/S13 vad linie => exista drum inainte
#define FINISH_CONFIRM        (10 * SAMPLING_BOOST)  
                                   // Trebuie sa fie MAI MARE decat timpul de trecere peste o intersectie in cruce
                                   // si MAI MIC decat timpul de trecere peste banda de final. De calibrat pe pista.
#define FINISH_GAP_TOLERANCE  (3 * SAMPLING_BOOST)   // cate cicluri "nu tot negru" toleram pe banda (palpairi de senzor)
// === OPTIMIZARE TRASEU ===
#define PATH_MAX_LEN          100  // numar maxim de decizii inregistrate
#define RIGHT_EXIT_MASK       0x01 // S10 (cel mai din dreapta)  - folosit si de set_direction
#define LEFT_EXIT_MASK        0x20 // S15 (cel mai din stanga)   - folosit si de set_direction
#define SW3_DEBOUNCE          (10 * SAMPLING_BOOST)  // ~20 ms apasat ca sa conteze

// #define TURN_TIMEOUT         400   // ~2 s de rotire fara linie => STOP

#define TURN_OFFSET 3

// === VARIABLES ===

uint8_t sensor_data, prev_sensor_data = 0;
int speedL = 0;
int speedR = 0;
bool RIGHT_FIRST = 1;
bool brake_now = false;

int get_line_error(uint8_t sensors)
{
    int weights[] = {-80, -40, -5, 5, 40, 80};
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
        }
        i++;
        mask >>= 1;
    }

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

    // OBS! Steering is negative for left, pozitive for right
    int steering = (int)((Kp * P) + (Kd * D));
    if (steering > STEERING_MAX)
        steering = STEERING_MAX;
    if (steering < -STEERING_MAX)
        steering = -STEERING_MAX;
    int boost = 0;

    // Ambele motoare: negativ = inainte.
    // Steering negativ (linia in stanga) => roata dreapta mai rapida, stanga mai lenta => vireaza stanga
    speedR = -(base_speed - steering + boost);
    speedL = -(base_speed + steering + boost);
}

// === MAZE LOGIC ===

typedef enum
{
    FORWARD,
    ADVANCE,        // 1: inainteaza (urmarind linia) pana rotile ajung in dreptul intersectiei
    PRE_TURN_BRAKE, // 2: franeaza inainte de pivotare
    PRE_TURN,       // 3: pivoteaza rapid pana iese de pe linia curenta
    TURN,           // 4: pivoteaza rapid pana un senzor atinge linia noua
    TURN_SLOW,      // 5: pivoteaza lent pana linia e pe senzorii din mijloc
    BRAKE,          // 6: franare scurta dupa viraj
    STOP            // 7: oprit (banda de final)
} States;

typedef enum
{
    LEFT,
    RIGHT,
    REVERSE,
    STRAIGHT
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

// contoare pentru debounce
int emptyCnt = 0;
int junctionCnt = 0;
int junctionExitCnt = 0;
bool junctionSeen = false;
uint8_t junction_mask = 0;      // OR peste toate citirile din intersectie (ce brate au existat)
bool straight_seen = false;     // S12/S13 au vazut linie la finalul lui ADVANCE
int stateCnt = 0;       // cicluri petrecute in starea curenta
int finishCnt = 0;      // cicluri cu toti cei 6 senzori pe negru (cu toleranta la palpairi)
int finishGap = 0;      // cicluri consecutive in care NU toti senzorii au fost pe negru
int postTurnCnt = 0;

Detection detect_track(uint8_t sensors)
{
    int active_count = 0;

    uint8_t mask = 1 << ((sizeof(uint8_t) << 3) - 1);
    mask >>= 2; // first two bits are irrelevant, skip them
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

// Regula mainii drepte (sau stangi daca RIGHT_FIRST = 0):
//   viraj simplu dreapta  -> RIGHT        viraj simplu stanga -> LEFT
//   intersectie cu dreapta -> RIGHT       intersectie fara dreapta, cu drum inainte -> STRAIGHT
//   T (stanga+dreapta, fara inainte) -> RIGHT
Direction set_direction(uint8_t mask, bool straight)
{
    bool right = mask & RIGHT_EXIT_MASK; // S10 (cel mai din dreapta)
    bool left  = mask & LEFT_EXIT_MASK;  // S15 (cel mai din stanga)

    if (RIGHT_FIRST)
    {
        if (right)    return RIGHT;
        if (straight) return STRAIGHT;
        if (left)     return LEFT;
    }
    else
    {
        if (left)     return LEFT;
        if (straight) return STRAIGHT;
        if (right)    return RIGHT;
    }
    return REVERSE;
}

void setEngine(Direction dir, int speed)
{
    if (dir == LEFT)
    {
        speedL = 2 * speed + TURN_OFFSET*2;
        speedR = -speed;
    }
    else
    {
        speedL = -speed ;
        speedR = 2 * speed + TURN_OFFSET*2;
    }
}

static inline bool center_on_line(uint8_t sensors)
{
    return CHECK_BIT(sensors, 2) || CHECK_BIT(sensors, 3);
}

static void enterState(States s)
{
    curState = s;
    stateCnt = 0;
}

static void resetMazeCounters(void)
{
    emptyCnt = 0;
    junctionCnt = 0;
    junctionExitCnt = 0;
    junctionSeen = false;
    junction_mask = 0;
}

// ==========================================================
//   OPTIMIZARE TRASEU
//   Tura 1 (EXPLORE): regula mainii drepte; la fiecare intersectie reala (>=2 iesiri)
//     si la fiecare capat de drum se salveaza decizia: 'R', 'S', 'L', 'B'.
//     Dupa fiecare adaugare, secventele X-B-Y se simplifica (unghiuri: S=0 R=90 B=180 L=270).
//   Tura 2+ (REPLAY): la intersectiile reale se executa urmatoarea litera din traseu.
//     Verificare de siguranta: daca litera cere o iesire care nu exista (sau traseul s-a terminat,
//     sau apare un capat de drum), robotul trece in FALLBACK = regula mainii drepte pana la final.
// ==========================================================
typedef enum
{
    MODE_EXPLORE,
    MODE_REPLAY,
    MODE_FALLBACK
} RunMode;

RunMode runMode = MODE_EXPLORE;
char path[PATH_MAX_LEN];
int pathLen = 0;
int replayIdx = 0;
int sw3Cnt = 0;
bool sw3Armed = false;

static int letter_to_angle(char c)
{
    switch (c)
    {
    case 'R': return 90;
    case 'B': return 180;
    case 'L': return 270;
    default:  return 0; // 'S'
    }
}

static char angle_to_letter(int a)
{
    switch (a % 360)
    {
    case 90:  return 'R';
    case 180: return 'B';
    case 270: return 'L';
    default:  return 'S';
    }
}

static char direction_to_letter(Direction d)
{
    switch (d)
    {
    case RIGHT:   return 'R';
    case LEFT:    return 'L';
    case REVERSE: return 'B';
    default:      return 'S';
    }
}

static Direction letter_to_direction(char c)
{
    switch (c)
    {
    case 'R': return RIGHT;
    case 'L': return LEFT;
    case 'B': return REVERSE;
    default:  return STRAIGHT;
    }
}

// adauga o decizie si simplifica X-B-Y cat timp se poate
static void path_push(char c)
{
    if (pathLen >= PATH_MAX_LEN)
        return;
    path[pathLen++] = c;

    while (pathLen >= 3 && path[pathLen - 2] == 'B')
    {
        int sum = letter_to_angle(path[pathLen - 3]) +
                  letter_to_angle(path[pathLen - 2]) +
                  letter_to_angle(path[pathLen - 1]);
        pathLen -= 3;
        path[pathLen++] = angle_to_letter(sum);
    }
}

static void path_print(void)
{
    if (DEBUG_PRINT)
    {
        PRINTF("TRASEU (%d): ", pathLen);
        for (int i = 0; i < pathLen; i++)
            PRINTF("%c", path[i]);
        PRINTF("\n");
    }
}

// decizia la finalul lui ADVANCE, in functie de modul curent
static Direction decide_at_junction(uint8_t mask, bool straight)
{
    bool right = mask & RIGHT_EXIT_MASK;
    bool left  = mask & LEFT_EXIT_MASK;
    int exits  = (int)right + (int)left + (int)straight;

    Direction ruleDir = set_direction(mask, straight);

    // viraj simplu (o singura iesire) sau citire ciudata: nu e o decizie, nu se inregistreaza
    if (exits < 2)
        return ruleDir;

    if (runMode == MODE_EXPLORE)
    {
        path_push(direction_to_letter(ruleDir));
        return ruleDir;
    }

    if (runMode == MODE_REPLAY)
    {
        if (replayIdx < pathLen)
        {
            char c = path[replayIdx];
            bool available = (c == 'R' && right) || (c == 'L' && left) || (c == 'S' && straight);
            if (available)
            {
                replayIdx++;
                return letter_to_direction(c);
            }
        }
        // verificare de siguranta picata: traseul nu se potriveste cu ce vede robotul
        runMode = MODE_FALLBACK;
        if (DEBUG_PRINT)
            PRINTF("REPLAY desincronizat la pasul %d -> FALLBACK\n", replayIdx);
    }

    return ruleDir; // FALLBACK: regula mainii drepte
}

static void on_dead_end(void)
{
    if (runMode == MODE_EXPLORE)
        path_push('B');
    else if (runMode == MODE_REPLAY)
    {
        // in traseul optimizat nu ar trebui sa existe capete de drum
        runMode = MODE_FALLBACK;
        if (DEBUG_PRINT)
            PRINTF("REPLAY: capat de drum neasteptat -> FALLBACK\n");
    }
}

static void sw3_init(void)
{
    // SW3 = P0_6, activ pe 0. Nu e configurat in pin_mux.c, il configuram aici.
    // (clock-urile pentru PORT0 si GPIO0 sunt deja pornite de BOARD_InitBootPins)
    PORT_SetPinMux(PORT0, BOARD_SW3_GPIO_PIN, kPORT_MuxAlt0);
    PORT0->PCR[BOARD_SW3_GPIO_PIN] |= PORT_PCR_IBE_MASK | PORT_PCR_PE_MASK | PORT_PCR_PS_MASK; // input + pull-up

    gpio_pin_config_t sw3_config = {
        .pinDirection = kGPIO_DigitalInput,
        .outputLogic = 0U
    };
    GPIO_PinInit(BOARD_SW3_GPIO, BOARD_SW3_GPIO_PIN, &sw3_config);
}

static inline bool sw3_pressed(void)
{
    return GPIO_PinRead(BOARD_SW3_GPIO, BOARD_SW3_GPIO_PIN) == 0U;
}

static void start_replay(void)
{
    runMode = (pathLen > 0) ? MODE_REPLAY : MODE_FALLBACK;
    replayIdx = 0;
    resetMazeCounters();
    postTurnCnt = 0;
    finishCnt = 0;
    finishGap = 0;
    emptyCnt = 0;
    last_error = 0;
    curDetection = LINE;
    enterState(FORWARD);
}

void updateState()
{
    stateCnt++;

    // --- banda de final: toti cei 6 senzori pe negru, mult timp ---
    if (curState == FORWARD || curState == ADVANCE)
    {
        if ((sensor_data & 0x3F) == 0x3F)
        {
            finishCnt++;
            finishGap = 0;
        }
        else if (finishCnt > 0 && ++finishGap > FINISH_GAP_TOLERANCE)
        {
            finishCnt = 0; // chiar am iesit de pe negru (ex. a fost doar o intersectie)
            finishGap = 0;
        }
        if (finishCnt >= FINISH_CONFIRM)
        {
            enterState(STOP);
            sw3Cnt = 0;
            sw3Armed = false;
            path_print();
            return;
        }
    }
    else
    {
        finishCnt = 0;
        finishGap = 0;
    }

    switch (curState)
    {
    case FORWARD:
    
        if (postTurnCnt > 0)
            postTurnCnt--;

        // --- intersectie cu debounce ---
        if (curDetection == JUNCTION)
        {
            junctionExitCnt = 0;
            if (postTurnCnt == 0)
            {
                junction_mask |= sensor_data; // adunam bratele inca de la primul esantion
                if (++junctionCnt >= JUNCTION_CONFIRM)
                    junctionSeen = true;
            }
        }
        else
        {
            junctionCnt = 0;
            if (!junctionSeen)
                junction_mask = 0; // a fost doar zgomot, nu intersectie
            if (junctionSeen && ++junctionExitCnt >= JUNCTION_EXIT_CONFIRM)
            {
                // decizia se ia la finalul lui ADVANCE, cand stim si daca exista drum inainte
                uint8_t mask = junction_mask;
                resetMazeCounters();
                junction_mask = mask;
                straight_seen = false;
                enterState(ADVANCE);
                break;
            }
        }

        // --- capat de drum cu debounce ---
        emptyCnt = (curDetection == EMPTY) ? emptyCnt + 1 : 0;
        if (emptyCnt >= EMPTY_CONFIRM && !junctionSeen)
        {
            direction = REVERSE;
            on_dead_end();
            resetMazeCounters();
            enterState(PRE_TURN_BRAKE);
        }
        break;

    case ADVANCE:
        // in ultimele cicluri din ADVANCE verificam daca linia continua inainte
        if (stateCnt > ADVANCE_CYCLES - STRAIGHT_CHECK_CYCLES && center_on_line(sensor_data))
            straight_seen = true;

        // cat timp senzorul e pe negru complet nu decidem virajul: poate fi banda de final,
        // continuam inainte pana se confirma STOP sau pana se termina negrul
        if (stateCnt >= ADVANCE_CYCLES && finishCnt == 0)
        {
            direction = decide_at_junction(junction_mask, straight_seen);
            junction_mask = 0;

            if (direction == STRAIGHT)
            {
                // drum inainte: fara pivotare, continuam pe linie
                last_error = get_line_error(sensor_data);
                postTurnCnt = POST_TURN_IGNORE;
                resetMazeCounters();
                enterState(FORWARD);
            }
            else
            {
                enterState(PRE_TURN_BRAKE);
            }
        }
        break;

    case PRE_TURN_BRAKE:
        if (stateCnt >= PRE_TURN_BRAKE_CYCLES)
            enterState(PRE_TURN);
        break;

    case PRE_TURN:
        // asteapta pana iese de pe linia curenta (la T / capat de drum e deja EMPTY => trece direct)
        if (curDetection == EMPTY)
            enterState(TURN);
        // else if (stateCnt >= TURN_TIMEOUT)
        //     enterState(STOP);
        break;

    case TURN:
        // rotire rapida pana cand orice senzor atinge linia noua
        if (curDetection != EMPTY)
            enterState(TURN_SLOW);
        // else if (stateCnt >= TURN_TIMEOUT)
        //     enterState(STOP);
        break;

    case TURN_SLOW:
        // rotire lenta; iese doar cand linia e pe senzorii din mijloc, nu pe margine
        if (curDetection == LINE && center_on_line(sensor_data))
            enterState(BRAKE);
        // else if (stateCnt >= TURN_TIMEOUT)
        //     enterState(STOP);
        break;

    case BRAKE:
        if (stateCnt >= BRAKE_CYCLES)
        {
            // fara salt pe termenul D la reintrarea in PID
            last_error = get_line_error(sensor_data);
            postTurnCnt = POST_TURN_IGNORE;
            resetMazeCounters();
            enterState(FORWARD);
        }
        break;

    case STOP:
        // asteapta SW3: apasare (debounce) si apoi eliberare => pornim traseul optimizat.
        // Pornim la ELIBERARE, ca robotul sa nu plece cat timp ai mana pe el.
        if (sw3_pressed())
        {
            if (++sw3Cnt >= SW3_DEBOUNCE)
                sw3Armed = true;
        }
        else
        {
            sw3Cnt = 0;
            if (sw3Armed)
            {
                sw3Armed = false;
                start_replay();
            }
        }
        break;

    default:
        break;
    }
}

void stateAction()
{
    brake_now = false;

    switch (curState)
    {
    case FORWARD:
        //prevetns correcting in 3-way intersections
        if (curDetection == JUNCTION) { speedL = -base_speed; speedR = -base_speed; }
        else pidDrive();
        break;

    case ADVANCE:
        if (curDetection == LINE && center_on_line(sensor_data))
        {
            // linie sub senzorii din mijloc: o urmarim, ca rotile sa ajunga centrate pe intersectie.
            // NU urmarim bucati de brat vazute doar pe margine (ar roti robotul inainte de pivotare)
            pidDrive();
        }
        else
        {
            // fara linie (ex. T): drept inainte, fara corectie
            speedL = -base_speed;
            speedR = -base_speed;
        }
        break;

    case PRE_TURN:
    case TURN:
        setEngine(direction, TURN_SPEED_FAST);
        break;

    case TURN_SLOW:
        setEngine(direction, TURN_SPEED_SLOW);
        break;

    case PRE_TURN_BRAKE:
    case BRAKE:
        brake_now = true;
        speedL = 0;
        speedR = 0;
        break;

    case STOP:
        // oprire definitiva la final: franare activa
        brake_now = true;
        speedL = 0;
        speedR = 0;
        break;

    default:
        speedL = 0;
        speedR = 0;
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

    sw3_init();

    delay_ms_blocking(100);

    while (1)
    {

        // READINGS
        prev_sensor_data = sensor_data;
        sensor_data = read_sensors();
        prevDetection = curDetection;
        curDetection = detect_track(sensor_data);

        updateState();
        stateAction();

        // DEBUG PRINTS
        if (DEBUG_PRINT)
        {
        	binprintf(sensor_data);
            PRINTF("error: %d; ", error);
            PRINTF("state:%d detect:%d \n", curState, curDetection);
        }

        // drive Motors
        // OBS! motor 1 = roata DREAPTA, motor 2 = roata STANGA => speedR se da primul
        if (brake_now)
            HbridgeBrake(&g_hbridge);
        else
            HbridgeSpeed(&g_hbridge, speedR, speedL);

        // test motoare:
        // HbridgeSpeed(&g_hbridge, 60, 0);

        //
        delay_ms_blocking(4 / SAMPLING_BOOST);
    }
}
