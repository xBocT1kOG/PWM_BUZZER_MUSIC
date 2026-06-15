#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "esp_adc/adc_oneshot.h"

// --- ПИНЫ ---
#define PIN_LED_1 4
#define PIN_LED_2 5
#define PIN_LED_3 6
#define PIN_LED_4 7
#define PIN_LED_5 15
#define PIN_LED_6 16
const int led_pins[6] = {PIN_LED_1, PIN_LED_2, PIN_LED_3, PIN_LED_4, PIN_LED_5, PIN_LED_6};

#define PIN_BUZZER 17
#define PIN_BTN_LEDS 18
#define PIN_BTN_MELODY 3
#define PIN_POT_ADC ADC_CHANNEL_7 // GPIO 8 на ESP32-S3

// --- ГЛОБАЛЬНЫЕ ФЛАГИ ---
volatile bool leds_active = false;
volatile bool melody_active = false;
volatile int64_t last_btn_leds_time = 0;
volatile int64_t last_btn_melody_time = 0;

adc_oneshot_unit_handle_t adc_handle;

// --- СТРУКТУРА ДЛЯ ЛЭДОВ ---
typedef struct {
    uint32_t current_time_ms;
    uint32_t target_duration_ms;
    bool fading_up;
} led_state_t;
led_state_t leds[6];

// --- МЕЛОДИЯ (A-ha - Take On Me, фрагмент) ---
// Частоты нот (Герцы)
#define NOTE_FS5 740
#define NOTE_D5  587
#define NOTE_B4  494
#define NOTE_E5  659
#define NOTE_GS5 831
#define NOTE_A5  880
#define REST     0

const uint32_t melody_notes[] = {NOTE_FS5, NOTE_FS5, NOTE_D5, NOTE_B4, REST, NOTE_B4, REST, NOTE_E5, REST, NOTE_E5, REST, NOTE_E5, NOTE_GS5, NOTE_GS5, NOTE_A5, NOTE_E5};
const uint32_t melody_durations[] = {200, 200, 200, 200, 100, 200, 100, 200, 100, 200, 100, 200, 200, 200, 200, 400};
const int MELODY_LENGTH = sizeof(melody_notes) / sizeof(melody_notes[0]);
volatile int current_note_index = 0;
esp_timer_handle_t melody_timer;

// --- ОБРАБОТЧИКИ ПРЕРЫВАНИЙ КНОПОК ---
static void IRAM_ATTR btn_leds_isr(void* arg) {
    int64_t now = esp_timer_get_time();
    if (now - last_btn_leds_time > 200000) {
        if (gpio_get_level(PIN_BTN_LEDS) == 0) {
            leds_active = !leds_active;
            last_btn_leds_time = now;
        }
    }
}

static void IRAM_ATTR btn_melody_isr(void* arg) {
    int64_t now = esp_timer_get_time();
    if (now - last_btn_melody_time > 200000) {
        if (gpio_get_level(PIN_BTN_MELODY) == 0) {
            melody_active = !melody_active;
            last_btn_melody_time = now;
        }
    }
}

// --- ТАЙМЕР ЛЭДОВ (Вызывается каждые 10 мс) ---
static void led_timer_cb(void* arg) {
    if (!leds_active) {
        // Гасим все
        for (int i = 0; i < 6; i++) {
            ledc_set_duty(LEDC_LOW_SPEED_MODE, i, 0);
            ledc_update_duty(LEDC_LOW_SPEED_MODE, i);
        }
        return;
    }

    for (int i = 0; i < 6; i++) {
        leds[i].current_time_ms += 10; // Шаг таймера 10мс

        if (leds[i].current_time_ms >= leds[i].target_duration_ms) {
            // Меняем направление и задаем новое случайное время
            leds[i].fading_up = !leds[i].fading_up;
            leds[i].current_time_ms = 0;
            if (leds[i].fading_up) {
                // esp_random() выдает огромное число, берем остаток от деления
                leds[i].target_duration_ms = (esp_random() % 251) + 250; // 250 - 500
            }
        }

        // Математика ШИМ (0-255)
        uint32_t duty = (leds[i].current_time_ms * 255) / leds[i].target_duration_ms;
        if (!leds[i].fading_up) duty = 255 - duty;

        ledc_set_duty(LEDC_LOW_SPEED_MODE, i, duty);
        ledc_update_duty(LEDC_LOW_SPEED_MODE, i);
    }
}

// --- ТАЙМЕР МЕЛОДИИ (Асинхронный автомат) ---
static void melody_timer_cb(void* arg) {
    if (!melody_active) {
        // Инвертированный бузер: 255 (HIGH) = Молчит
        ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_6, 256);
        ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_6);
        // Запускаем проверку через 100мс
        esp_timer_start_once(melody_timer, 100000); 
        return;
    }

    uint32_t freq = melody_notes[current_note_index];
    uint32_t duration = melody_durations[current_note_index];

    if (freq == REST) {
        ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_6, 255); // Молчит
        ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_6);
    } else {
        // Читаем громкость с потенциометра
        int adc_raw = 0;
        adc_oneshot_read(adc_handle, PIN_POT_ADC, &adc_raw);

        // Инвертированная громкость: 
        // ADC 0 (выкручен в 0) -> Duty 255 (Тишина)
        // ADC 4095 (выкручен в макс) -> Duty 127 (50% ШИМ, Макс громкость)
        uint32_t target_duty = 256 - (adc_raw * 128 / 4095);

        ledc_set_freq(LEDC_LOW_SPEED_MODE, LEDC_TIMER_1, freq);
        ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_6, target_duty);
        ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_6);
    }

    current_note_index = (current_note_index + 1) % MELODY_LENGTH;
    
    // Перезапускаем таймер на длину текущей ноты
    esp_timer_start_once(melody_timer, duration * 1000);
}

void app_main(void) {
    // 1. Инициализация АЦП
    adc_oneshot_unit_init_cfg_t init_config = {.unit_id = ADC_UNIT_1};
    adc_oneshot_new_unit(&init_config, &adc_handle);
    adc_oneshot_chan_cfg_t config = {.bitwidth = ADC_BITWIDTH_12, .atten = ADC_ATTEN_DB_11};
    adc_oneshot_config_channel(adc_handle, PIN_POT_ADC, &config);

    // 2. Инициализация LEDC (ШИМ)
    // Таймер 0 для ЛЭДов (5 кГц)
    ledc_timer_config_t led_timer_cfg = {
        .speed_mode = LEDC_LOW_SPEED_MODE, .timer_num = LEDC_TIMER_0,
        .duty_resolution = LEDC_TIMER_8_BIT, .freq_hz = 5000, .clk_cfg = LEDC_AUTO_CLK
    };
    ledc_timer_config(&led_timer_cfg);

    // Таймер 1 для Бузера (частота будет меняться, ставим пока 1 кГц)
    ledc_timer_config_t buzz_timer_cfg = {
        .speed_mode = LEDC_LOW_SPEED_MODE, .timer_num = LEDC_TIMER_1,
        .duty_resolution = LEDC_TIMER_8_BIT, .freq_hz = 1000, .clk_cfg = LEDC_AUTO_CLK
    };
    ledc_timer_config(&buzz_timer_cfg);

    // Подключаем 6 каналов для ЛЭДов
    for (int i = 0; i < 6; i++) {
        ledc_channel_config_t channel_cfg = {
            .gpio_num = led_pins[i], .speed_mode = LEDC_LOW_SPEED_MODE,
            .channel = i, .timer_sel = LEDC_TIMER_0, .duty = 0
        };
        ledc_channel_config(&channel_cfg);
        
        // Инициализируем стартовые значения
        leds[i].current_time_ms = 0;
        leds[i].target_duration_ms = (esp_random() % 251) + 250;
        leds[i].fading_up = true;
    }

    // Подключаем канал для Бузера
    ledc_channel_config_t buzz_channel_cfg = {
        .gpio_num = PIN_BUZZER, .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_6, .timer_sel = LEDC_TIMER_1, .duty = 255 // Инвертированная тишина
    };
    ledc_channel_config(&buzz_channel_cfg);

    // 3. Настройка кнопок
    gpio_config_t btn_conf = {
        .pin_bit_mask = (1ULL << PIN_BTN_LEDS) | (1ULL << PIN_BTN_MELODY),
        .mode = GPIO_MODE_INPUT, .pull_up_en = 1, .intr_type = GPIO_INTR_NEGEDGE
    };
    gpio_config(&btn_conf);
    gpio_install_isr_service(0);
    gpio_isr_handler_add(PIN_BTN_LEDS, btn_leds_isr, NULL);
    gpio_isr_handler_add(PIN_BTN_MELODY, btn_melody_isr, NULL);

    // 4. Запуск таймеров
    const esp_timer_create_args_t led_timer_args = {.callback = &led_timer_cb};
    esp_timer_handle_t led_timer;
    esp_timer_create(&led_timer_args, &led_timer);
    esp_timer_start_periodic(led_timer, 10000); // Каждые 10 мс

    const esp_timer_create_args_t melody_timer_args = {.callback = &melody_timer_cb};
    esp_timer_create(&melody_timer_args, &melody_timer);
    esp_timer_start_once(melody_timer, 100000); // Стартуем мелодию

    // Главный цикл абсолютно пуст и не жрет ресурсы!
}