/*
 * VINA FE - ATtiny13A Dual-Mode Relay Controller Firmware
 * Hardware: HP250418 01569 GBF ver 2_1 (mach tao tre 1-5s attiny13)
 *
 * Pinout (ATtiny13A SOIC-8):
 *   Pin 1 (PB5 / RESET) : ISP RESET (R1 pull-up, C4 cap)
 *   Pin 2 (PB3)         : Relay Output (via R2 -> Q1 NPN -> RL1 + LED D3), Active HIGH
 *   Pin 3 (PB4 / ADC2)  : 20K Potentiometer Wiper (0..5V)
 *   Pin 4 (GND)         : Ground
 *   Pin 5 (PB0 / MOSI)  : Jumper NPN/PNP via R6 (HIGH = NPN, LOW = PNP)
 *   Pin 6 (PB1 / MISO)  : Sensor IN via R4 + Zener D1 + R5(10K) to PB2
 *   Pin 7 (PB2 / SCK)   : Pull-up/Pull-down assist via R5(10K), Header PB2 to GND
 *   Pin 8 (VCC)         : +5V (from U2 7805)
 *
 * Clock: Internal 9.6 MHz / 8 = 1.2 MHz (Factory Default Fuses: LFUSE=0x6A, HFUSE=0xFF)
 *
 * Modes (configured via patchable Flash struct `g_cfg`):
 *   MODE 0 - Bon Tieu Nam (Cach A - 2-Stage Urinal Flusher):
 *     1. Sensor active >= detect_ds  -> Relay ON for T (from 20K pot: t_min_ds..t_max_ds)
 *     2. After T                     -> Relay OFF (wait for person to leave)
 *     3. Sensor inactive >= leave_ds -> Relay ON for mult * T (default 3 * T)
 *     4. After mult * T              -> Relay OFF, return to IDLE
 *
 *   MODE 1 - Xa Nuoc Khong Delay (Direct Flush):
 *     - Sensor active (debounced)    -> Relay ON
 *     - Sensor inactive (debounced)  -> Relay OFF
 *     - Optional safety auto-off if max_on_sec > 0
 */

#define F_CPU 1200000UL

#include <avr/io.h>
#include <avr/interrupt.h>
#include <avr/pgmspace.h>
#include <avr/wdt.h>
#include <stdint.h>

/* Pin definitions */
#define PIN_MODE_SEL   PB0   /* Jumper NPN(HIGH) / PNP(LOW) via R6 */
#define PIN_SENSOR_IN  PB1   /* Sensor input via R4 + Zener D1 */
#define PIN_PULL_CTRL  PB2   /* Connected to PB1 via R5 (10K) & header PB2->GND */
#define PIN_RELAY      PB3   /* Relay Q1 + LED D3 (HIGH = ON) */
#define PIN_POT        PB4   /* ADC2 - 20K potentiometer */

#define RELAY_ON()     (PORTB |=  (1 << PIN_RELAY))
#define RELAY_OFF()    (PORTB &= ~(1 << PIN_RELAY))

/* Default build-time overrides (can also be patched directly in .hex) */
#ifndef CFG_MODE
#define CFG_MODE          0     /* 0 = Bon Tieu Nam, 1 = Xa Khong Delay */
#endif
#ifndef CFG_T_MIN_DS
#define CFG_T_MIN_DS      10    /* 1.0 s */
#endif
#ifndef CFG_T_MAX_DS
#define CFG_T_MAX_DS      50    /* 5.0 s */
#endif
#ifndef CFG_MULT
#define CFG_MULT          3     /* x3 for 2nd flush */
#endif
#ifndef CFG_DETECT_DS
#define CFG_DETECT_DS     5     /* 0.5 s person detect filter */
#endif
#ifndef CFG_LEAVE_DS
#define CFG_LEAVE_DS      5     /* 0.5 s person leave filter */
#endif
#ifndef CFG_DEBOUNCE_10MS
#define CFG_DEBOUNCE_10MS 5     /* 50 ms debounce for direct mode */
#endif
#ifndef CFG_MAX_ON_SEC
#define CFG_MAX_ON_SEC    0     /* 0 = disabled; >0 = auto cut-off seconds */
#endif

typedef struct {
    uint8_t magic[4];       /* 0xA5, 0x5A, 0xF1, 0x13 */
    uint8_t mode;           /* 0 = Bon Tieu Nam, 1 = Xa Khong Delay */
    uint8_t t_min_ds;       /* Min T in 0.1s units (e.g. 10 = 1.0s) */
    uint8_t t_max_ds;       /* Max T in 0.1s units (e.g. 50 = 5.0s) */
    uint8_t mult;           /* 2nd flush multiplier (e.g. 3 => 3*T) */
    uint8_t detect_ds;      /* Person detect filter in 0.1s (e.g. 5 = 0.5s) */
    uint8_t leave_ds;       /* Person leave filter in 0.1s (e.g. 5 = 0.5s) */
    uint8_t debounce_10ms;  /* Direct mode debounce in 10ms (e.g. 5 = 50ms) */
    uint8_t max_on_sec;     /* Direct mode max ON seconds (0 = unlimited) */
} config_t;

/* Kept in Flash with fixed magic marker so the Web Configurator can patch .hex directly */
const config_t g_cfg PROGMEM __attribute__((used)) = {
    { 0xA5, 0x5A, 0xF1, 0x13 },
    CFG_MODE,
    CFG_T_MIN_DS,
    CFG_T_MAX_DS,
    CFG_MULT,
    CFG_DETECT_DS,
    CFG_LEAVE_DS,
    CFG_DEBOUNCE_10MS,
    CFG_MAX_ON_SEC
};

/* Force runtime LPM read from Flash so -Os never constant-folds g_cfg fields */
static uint8_t cfg_read(uint8_t offset) {
    const uint8_t *base = (const uint8_t *)&g_cfg;
    __asm__ volatile ("" : "+r" (base));
    return pgm_read_byte(base + offset);
}

#define CFG_OFF_MODE          4
#define CFG_OFF_T_MIN_DS      5
#define CFG_OFF_T_MAX_DS      6
#define CFG_OFF_MULT          7
#define CFG_OFF_DETECT_DS     8
#define CFG_OFF_LEAVE_DS      9
#define CFG_OFF_DEBOUNCE_10MS 10
#define CFG_OFF_MAX_ON_SEC    11

/* 10 ms system tick counter driven by Timer0 CTC @ 1 kHz */
static volatile uint8_t g_ms_sub = 0;
static volatile uint8_t g_tick_10ms = 0;

ISR(TIM0_COMPA_vect) {
    uint8_t s = g_ms_sub + 1;
    if (s >= 10) {
        s = 0;
        g_tick_10ms++;
    }
    g_ms_sub = s;
}

static void timer0_init(void) {
    /* 1.2 MHz / 8 = 150 kHz; OCR0A = 149 => 150000 / 150 = 1000 Hz (1.000 ms) */
    TCCR0A = (1 << WGM01);
    TCCR0B = (1 << CS01);
    OCR0A  = 149;
    TIMSK0 = (1 << OCIE0A);
}

static void adc_init(void) {
    /* VCC ref, Left-Adjust (8-bit in ADCH), Channel ADC2 (PB4 => MUX1=1, MUX0=0) */
    ADMUX  = (1 << ADLAR) | (1 << MUX1);
    /* Enable ADC, Prescaler /16 => 1.2 MHz / 16 = 75 kHz (ideal 50-200 kHz) */
    ADCSRA = (1 << ADEN) | (1 << ADPS2);
    /* Disable digital input buffer on PB4 (ADC2) to reduce noise/power */
    DIDR0  = (1 << ADC2D);
}

static uint8_t adc_read_avg(void) {
    uint16_t sum = 0;
    for (uint8_t i = 0; i < 4; i++) {
        ADCSRA |= (1 << ADSC);
        while (ADCSRA & (1 << ADSC)) { }
        sum += ADCH;
    }
    return (uint8_t)(sum >> 2);
}

/* Read base delay T in 10ms ticks from 20K potentiometer */
static uint16_t read_pot_ticks(void) {
    uint8_t t_min = cfg_read(CFG_OFF_T_MIN_DS);
    uint8_t t_max = cfg_read(CFG_OFF_T_MAX_DS);
    if (t_max < t_min) {
        t_max = t_min;
    }
    uint8_t adc = adc_read_avg();
    uint8_t span = t_max - t_min;
    uint8_t t_ds = t_min + (uint8_t)(((uint16_t)adc * span + 127) >> 8);
    if (t_ds == 0) {
        t_ds = 1;
    }
    return (uint16_t)t_ds * 10; /* 0.1s => 10 ticks of 10ms */
}

static uint8_t wait_tick_10ms(void) {
    while (g_tick_10ms == 0) {
        wdt_reset();
    }
    cli();
    uint8_t dt = g_tick_10ms;
    g_tick_10ms = 0;
    sei();
    return dt;
}

static void delay_10ms_units(uint8_t ticks) {
    while (ticks > 0) {
        uint8_t dt = wait_tick_10ms();
        if (dt >= ticks) {
            ticks = 0;
        } else {
            ticks -= dt;
        }
    }
}

/* Read sensor active state (returns 1 if triggered, 0 if idle) */
static uint8_t is_sensor_active(uint8_t is_npn) {
    uint8_t pin_high = (PINB & (1 << PIN_SENSOR_IN)) ? 1 : 0;
    /* NPN sensor pulls IN LOW when triggered; PNP pulls IN HIGH when triggered */
    return is_npn ? (!pin_high) : pin_high;
}

/* Urinal states (Mode 0) */
enum {
    ST_IDLE = 0,
    ST_FLUSH1,
    ST_WAIT_LEAVE,
    ST_FLUSH2
};

int main(void) {
    /* 1. Immediately force Relay OFF on boot */
    RELAY_OFF();
    DDRB = (1 << PIN_RELAY);
    PORTB = 0x00; /* PB0 floating input (jumper drives via R6), PB3 LOW */

    /* 2. Init Timer0 + ADC + Watchdog (1s timeout) */
    timer0_init();
    adc_init();
    wdt_enable(WDTO_1S);
    sei();

    /* 3. Power-on settle delay (200ms) for 5V rail & external IR sensor */
    delay_10ms_units(20);

    /* 4. Read NPN/PNP jumper on PB0 (HIGH = NPN, LOW = PNP) */
    uint8_t is_npn = (PINB & (1 << PIN_MODE_SEL)) ? 1 : 0;

    /* 5. Safely configure PB1 & PB2 (R5 = 10K between PB1 and PB2) */
    if (is_npn) {
        /* Enable internal pull-up on PB1 and PB2 first to test if PB2 jumper is shorted to GND */
        PORTB |= (1 << PIN_SENSOR_IN) | (1 << PIN_PULL_CTRL);
        delay_10ms_units(1);
        if (PINB & (1 << PIN_PULL_CTRL)) {
            /* PB2 is NOT shorted to GND -> safe to drive HIGH for strong 10K pull-up via R5 */
            DDRB  |= (1 << PIN_PULL_CTRL);
            PORTB |= (1 << PIN_PULL_CTRL);
        }
        /* If PB2 read LOW (jumper installed), leave PB2 as INPUT_PULLUP so it never shorts VCC->GND */
    } else {
        /* PNP mode: PB2 OUTPUT LOW provides strong 10K pull-down via R5 (safe even with PB2 jumper) */
        PORTB &= ~((1 << PIN_SENSOR_IN) | (1 << PIN_PULL_CTRL));
        DDRB  |=  (1 << PIN_PULL_CTRL);
    }

    /* Extra 50ms settle after configuring pull-up/pull-down */
    delay_10ms_units(5);

    /* Discard first dummy ADC conversion */
    (void)adc_read_avg();

    uint8_t mode = cfg_read(CFG_OFF_MODE);

    if (mode == 0) {
        /* ==============================================================
         * MODE 0: BON TIEU NAM (Cach A - 2-Stage Urinal Flusher)
         * ============================================================== */
        uint8_t  state = ST_IDLE;
        uint16_t timer_ticks = 0;
        uint16_t filter_ticks = 0;
        uint16_t detect_req = (uint16_t)cfg_read(CFG_OFF_DETECT_DS) * 10;
        uint16_t leave_req  = (uint16_t)cfg_read(CFG_OFF_LEAVE_DS)  * 10;
        uint8_t  mult       = cfg_read(CFG_OFF_MULT);
        if (mult == 0) mult = 1;

        while (1) {
            uint8_t dt = wait_tick_10ms();
            uint8_t active = is_sensor_active(is_npn);

            switch (state) {
                case ST_IDLE:
                    RELAY_OFF();
                    if (active) {
                        filter_ticks += dt;
                        if (filter_ticks >= detect_req) {
                            filter_ticks = 0;
                            timer_ticks = read_pot_ticks();
                            RELAY_ON();
                            state = ST_FLUSH1;
                        }
                    } else {
                        filter_ticks = 0;
                    }
                    break;

                case ST_FLUSH1:
                    RELAY_ON();
                    if (timer_ticks > dt) {
                        timer_ticks -= dt;
                    } else {
                        timer_ticks = 0;
                        RELAY_OFF();
                        filter_ticks = 0;
                        state = ST_WAIT_LEAVE;
                    }
                    break;

                case ST_WAIT_LEAVE:
                    RELAY_OFF();
                    if (!active) {
                        filter_ticks += dt;
                        if (filter_ticks >= leave_req) {
                            filter_ticks = 0;
                            timer_ticks = read_pot_ticks() * mult;
                            RELAY_ON();
                            state = ST_FLUSH2;
                        }
                    } else {
                        filter_ticks = 0;
                    }
                    break;

                case ST_FLUSH2:
                    RELAY_ON();
                    if (timer_ticks > dt) {
                        timer_ticks -= dt;
                    } else {
                        timer_ticks = 0;
                        RELAY_OFF();
                        filter_ticks = 0;
                        state = ST_IDLE;
                    }
                    break;

                default:
                    RELAY_OFF();
                    state = ST_IDLE;
                    break;
            }
        }
    } else {
        /* ==============================================================
         * MODE 1: XA NUOC KHONG DELAY (Direct Sensor -> Relay)
         * ============================================================== */
        uint8_t  db_req = cfg_read(CFG_OFF_DEBOUNCE_10MS);
        uint8_t  max_s  = cfg_read(CFG_OFF_MAX_ON_SEC);
        uint16_t max_ticks = (uint16_t)max_s * 100;

        uint8_t  stable_active = 0;
        uint8_t  db_cnt = 0;
        uint16_t on_ticks = 0;
        uint8_t  lockout = 0;

        while (1) {
            uint8_t dt = wait_tick_10ms();
            uint8_t raw = is_sensor_active(is_npn);

            if (raw != stable_active) {
                db_cnt += dt;
                if (db_cnt >= db_req) {
                    stable_active = raw;
                    db_cnt = 0;
                }
            } else {
                db_cnt = 0;
            }

            if (stable_active) {
                if (!lockout) {
                    RELAY_ON();
                    if (max_s > 0) {
                        on_ticks += dt;
                        if (on_ticks >= max_ticks) {
                            RELAY_OFF();
                            lockout = 1;
                        }
                    }
                }
            } else {
                RELAY_OFF();
                on_ticks = 0;
                lockout = 0;
            }
        }
    }

    return 0;
}
