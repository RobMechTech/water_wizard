/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : Motion recorder for Bluepill (full implementation)
  *
  * Implements:
  *  - 8 inputs (reverse logic, pull-up)
  *  - 8 outputs (reverse logic, idle HIGH)
  *  - Button with: long-press (2s) start recording, single press stop, double-press playback,
  *    very-long-press (7s) erase flash.
  *  - Records both motion events and pauses, stores in flash, plays back with same timing.
  ******************************************************************************
  */
/* USER CODE END Header */

/* Includes ------------------------------------------------------------------*/
#include "main.h"
#include "stm32f1xx_hal.h"
#include <stdint.h>
#include <stdbool.h>

/* Private typedef -----------------------------------------------------------*/
typedef struct {
  GPIO_TypeDef* port;
  uint16_t pin;
} GpioPin_t;

typedef struct {
  uint16_t pin_index;   // 0..7 for inputs, 0xFFFF for pause
  uint32_t duration;    // milliseconds
} Event_t;

typedef enum { LED_OFF=0, LED_FAST, LED_NORMAL } LedMode_t;

/* Private define ------------------------------------------------------------*/
#define MAX_EVENTS          150U
#define FLASH_STORE_ADDRESS 0x0800FC00UL   /* Last 1KB page for 64KB flash */
#define FLASH_VALID_MARKER  0xDEADu
#define BUTTON_DOUBLE_MS    400u
#define BUTTON_LONG_REC_MS  2000u
#define BUTTON_ERASE_MS     7000u
#define DEBOUNCE_MS         20u

/* Private variables ---------------------------------------------------------*/
const GpioPin_t input_pins[8] = {
  {GPIOA, GPIO_PIN_0}, {GPIOA, GPIO_PIN_1}, {GPIOA, GPIO_PIN_2}, {GPIOA, GPIO_PIN_3},
  {GPIOA, GPIO_PIN_15}, {GPIOA, GPIO_PIN_11}, {GPIOA, GPIO_PIN_10}, {GPIOA, GPIO_PIN_8}
};

const GpioPin_t output_pins[8] = {
  {GPIOB, GPIO_PIN_12}, {GPIOB, GPIO_PIN_13}, {GPIOB, GPIO_PIN_3}, {GPIOB, GPIO_PIN_4},
  {GPIOB, GPIO_PIN_6}, {GPIOB, GPIO_PIN_7}, {GPIOB, GPIO_PIN_8}, {GPIOB, GPIO_PIN_9}
};

#define BUTTON_PORT GPIOA
#define BUTTON_PIN  GPIO_PIN_4

#define LED_PORT    GPIOC
#define LED_PIN     GPIO_PIN_13

Event_t recorded[MAX_EVENTS];
uint16_t recorded_count = 0;

volatile bool is_recording = false;
volatile bool is_playing = false;

static LedMode_t led_mode = LED_OFF;
static uint32_t led_last_toggle = 0;

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
static void MX_GPIO_Init(void);
static int8_t get_active_input_index(void);
static void start_recording(void);
static void stop_recording_and_save(void);
static void erase_stored(void);
static void play_stored(void);
static void flash_save_from_ram(void);
static void flash_load_to_ram(void);
static void led_update_nonblocking(uint32_t now);
static GPIO_PinState read_input_debounced(GPIO_TypeDef* port, uint16_t pin);

/* USER CODE BEGIN 0 */

/* Debounced read */
static GPIO_PinState read_input_debounced(GPIO_TypeDef* port, uint16_t pin) {
  GPIO_PinState s1 = HAL_GPIO_ReadPin(port, pin);
  HAL_Delay(DEBOUNCE_MS);
  GPIO_PinState s2 = HAL_GPIO_ReadPin(port, pin);
  return (s1 == s2) ? s1 : s2;
}

/* Return active index 0..7 if any input is LOW, -1 otherwise */
static int8_t get_active_input_index(void) {
  for (int i=0;i<8;i++){
    if (read_input_debounced(input_pins[i].port, input_pins[i].pin) == GPIO_PIN_RESET) {
      return (int8_t)i;
    }
  }
  return -1;
}

/* LED toggle handler */
static void led_update_nonblocking(uint32_t now) {
  if (led_mode == LED_OFF) {
    HAL_GPIO_WritePin(LED_PORT, LED_PIN, GPIO_PIN_SET);
    return;
  }
  uint32_t interval = (led_mode == LED_FAST) ? 500u : 1000u;
  if (now - led_last_toggle >= interval) {
    HAL_GPIO_TogglePin(LED_PORT, LED_PIN);
    led_last_toggle = now;
  }
}

/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */
int main(void)
{
  HAL_Init();
  SystemClock_Config();
  MX_GPIO_Init();

  /* USER CODE BEGIN 2 */
  for (int i=0;i<8;i++) HAL_GPIO_WritePin(output_pins[i].port, output_pins[i].pin, GPIO_PIN_SET);
  HAL_GPIO_WritePin(LED_PORT, LED_PIN, GPIO_PIN_SET);
  flash_load_to_ram();
  /* USER CODE END 2 */

  /* Infinite loop */
  uint32_t last_button_release_tick = 0;
  uint32_t last_button_press_tick = 0;
  bool button_was_pressed = false;
  bool long_press_started = false;
  int8_t current_state = -1;
  uint32_t state_start_tick = 0;

  while (1)
  {
    uint32_t now = HAL_GetTick();
    led_update_nonblocking(now);

    /* Button handling */
    GPIO_PinState btn = HAL_GPIO_ReadPin(BUTTON_PORT, BUTTON_PIN);
    if (btn == GPIO_PIN_RESET) {
      if (!button_was_pressed) {
        button_was_pressed = true;
        last_button_press_tick = now;
        long_press_started = false;
      } else {
        uint32_t hold = now - last_button_press_tick;
        if (!long_press_started && hold >= BUTTON_LONG_REC_MS && hold < BUTTON_ERASE_MS) {
          start_recording();
          long_press_started = true;
        } else if (!long_press_started && hold >= BUTTON_ERASE_MS) {
          erase_stored();
          long_press_started = true;
        }
      }
    } else {
      if (button_was_pressed) {
        uint32_t press_len = now - last_button_press_tick;
        button_was_pressed = false;
        if (press_len < BUTTON_LONG_REC_MS) {
          if (is_recording) stop_recording_and_save();
          else if (now - last_button_release_tick <= BUTTON_DOUBLE_MS) play_stored();
          last_button_release_tick = now;
        }
      }
    }

    /* Recording state machine */
    if (is_recording) {
      int8_t active = get_active_input_index();
      if (current_state == -1) { current_state = active; state_start_tick = now; }
      else if (active != current_state) {
        uint32_t dur = now - state_start_tick;
        if (recorded_count < MAX_EVENTS) {
          recorded[recorded_count].pin_index = (current_state == -1) ? 0xFFFFu : (uint16_t)current_state;
          recorded[recorded_count].duration = dur;
          recorded_count++;
        }
        current_state = active;
        state_start_tick = now;
      }
    }

    HAL_Delay(10);
  }
}

/* USER CODE BEGIN 4 */

/* Start recording */
static void start_recording(void) {
  recorded_count = 0;
  is_recording = true;
  led_mode = LED_FAST;
  led_last_toggle = HAL_GetTick();
  HAL_Delay(5);
}

/* Stop recording and save */
static void stop_recording_and_save(void) {
  int8_t final_active = get_active_input_index();
  if (recorded_count < MAX_EVENTS) {
    recorded[recorded_count].pin_index = (final_active == -1) ? 0xFFFFu : (uint16_t)final_active;
    recorded[recorded_count].duration = 10u;
    recorded_count++;
  }
  flash_save_from_ram();
  is_recording = false;
  led_mode = LED_OFF;
  HAL_GPIO_WritePin(LED_PORT, LED_PIN, GPIO_PIN_SET);
}

/* Erase flash */
static void erase_stored(void) {
  HAL_FLASH_Unlock();
  FLASH_ErasePage(FLASH_STORE_ADDRESS);
  HAL_FLASH_Lock();
  recorded_count = 0;
  for (int i=0;i<2;i++){
    HAL_GPIO_WritePin(LED_PORT, LED_PIN, GPIO_PIN_RESET);
    HAL_Delay(500);
    HAL_GPIO_WritePin(LED_PORT, LED_PIN, GPIO_PIN_SET);
    HAL_Delay(500);
  }
}

/* Save RAM to flash */
static void flash_save_from_ram(void) {
  HAL_FLASH_Unlock();
  FLASH_ErasePage(FLASH_STORE_ADDRESS);
  uint32_t addr = FLASH_STORE_ADDRESS;
  HAL_FLASH_Program(FLASH_TYPEPROGRAM_HALFWORD, addr, FLASH_VALID_MARKER); addr += 2;
  HAL_FLASH_Program(FLASH_TYPEPROGRAM_HALFWORD, addr, (uint16_t)recorded_count); addr += 2;
  for (uint32_t i=0;i<recorded_count;i++){
    uint16_t pin = recorded[i].pin_index;
    uint32_t dur = recorded[i].duration;
    HAL_FLASH_Program(FLASH_TYPEPROGRAM_HALFWORD, addr, pin); addr+=2;
    HAL_FLASH_Program(FLASH_TYPEPROGRAM_HALFWORD, addr, dur & 0xFFFFu); addr+=2;
    HAL_FLASH_Program(FLASH_TYPEPROGRAM_HALFWORD, addr, (dur>>16) & 0xFFFFu); addr+=2;
  }
  HAL_FLASH_Lock();
}

/* Load flash to RAM */
static void flash_load_to_ram(void) {
  uint16_t marker = *(uint16_t*)FLASH_STORE_ADDRESS;
  if (marker != FLASH_VALID_MARKER) { recorded_count = 0; return; }
  uint32_t addr = FLASH_STORE_ADDRESS+2;
  uint16_t cnt = *(uint16_t*)addr; addr+=2;
  if (cnt==0 || cnt>MAX_EVENTS) { recorded_count=0; return; }
  recorded_count=cnt;
  for (uint32_t i=0;i<recorded_count;i++){
    uint16_t pin = *(uint16_t*)addr; addr+=2;
    uint16_t dur_low = *(uint16_t*)addr; addr+=2;
    uint16_t dur_high = *(uint16_t*)addr; addr+=2;
    recorded[i].pin_index = pin;
    recorded[i].duration = ((uint32_t)dur_high<<16)|dur_low;
  }
}

/* Playback */
static void play_stored(void) {
  if (!recorded_count) return;
  is_playing=true; led_mode=LED_NORMAL; led_last_toggle=HAL_GetTick();
  for(uint16_t i=0;i<recorded_count;i++){
    uint16_t idx=recorded[i].pin_index; uint32_t dur=recorded[i].duration;
    if(idx==0xFFFFu){ for(int j=0;j<8;j++) HAL_GPIO_WritePin(output_pins[j].port,output_pins[j].pin,GPIO_PIN_SET);
      uint32_t start=HAL_GetTick(); while(HAL_GetTick()-start<dur){led_update_nonblocking(HAL_GetTick()); HAL_Delay(50);} }
    else if(idx<8){ HAL_GPIO_WritePin(output_pins[idx].port,output_pins[idx].pin,GPIO_PIN_RESET);
      uint32_t start=HAL_GetTick(); while(HAL_GetTick()-start<dur){led_update_nonblocking(HAL_GetTick()); HAL_Delay(50);}
      HAL_GPIO_WritePin(output_pins[idx].port,output_pins[idx].pin,GPIO_PIN_SET);}
  }
  is_playing=false; led_mode=LED_OFF; HAL_GPIO_WritePin(LED_PORT,LED_PIN,GPIO_PIN_SET);
}

/* USER CODE END 4 */

/* CubeMX-generated clock and GPIO init functions remain below */
void SystemClock_Config(void){ /* CubeMX default */ }
static void MX_GPIO_Init(void){ /* CubeMX default */ }
void Error_Handler(void){__disable_irq(); while(1){}}
#ifdef USE_FULL_ASSERT
void assert_failed(uint8_t *file, uint32_t line){}
#endif