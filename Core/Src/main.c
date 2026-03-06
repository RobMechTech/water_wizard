/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : Motion recorder for Bluepill (full implementation)
  *
  * Implements:
  *  - 8 inputs (reverse logic, pull-up)
  *  - 8 outputs (reverse logic, idle HIGH)
  *  - Button with:
  *      * short press (<2000 ms) : stop recording (if recording)
  *      * press 2000..3000 ms   : start recording (on release)
  *      * double short press    : playback
  *      * very-long press >=7000 ms : erase flash
  *  - Records both motion events and pauses, stores in flash, plays back with same timing.
  ******************************************************************************
  */
/* USER CODE END Header */

/* Includes ------------------------------------------------------------------*/
#include "main.h"
#include "stm32f1xx_hal.h"
#include "stm32f1xx_hal_flash.h" /* for HAL flash macros */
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

/* Private define ------------------------------------------------------------*/
#define MAX_EVENTS            150U
#define FLASH_STORE_ADDRESS   0x0800FC00UL   /* Last 1KB page for 64KB flash */
#define FLASH_VALID_MARKER    0xDEADu
#define BUTTON_DOUBLE_MS      400u
#define BUTTON_START_MIN_MS   2000u   /* 2s */
#define BUTTON_START_MAX_MS   3000u   /* 3s */
#define BUTTON_ERASE_MS       7000u
#define DEBOUNCE_MS           20u

/* Private variables ---------------------------------------------------------*/
const GpioPin_t input_pins[8] = {
  {GPIOA, GPIO_PIN_0}, {GPIOA, GPIO_PIN_1}, {GPIOA, GPIO_PIN_2}, {GPIOA, GPIO_PIN_3},
  {GPIOA, GPIO_PIN_15}, {GPIOA, GPIO_PIN_11}, {GPIOA, GPIO_PIN_10}, {GPIOA, GPIO_PIN_8}
};

const GpioPin_t output_pins[8] = {
  {GPIOB, GPIO_PIN_12}, {GPIOB, GPIO_PIN_13}, {GPIOB, GPIO_PIN_3}, {GPIOB, GPIO_PIN_4},
  {GPIOB, GPIO_PIN_6}, {GPIOB, GPIO_PIN_7}, {GPIOB, GPIO_PIN_8}, {GPIOB, GPIO_PIN_9}
};

/* Button and LED pins */
#define BUTTON_PORT GPIOA
#define BUTTON_PIN  GPIO_PIN_4

/* LED positive on PA6, negative to GND (active HIGH) */
#define LED_PORT    GPIOA
#define LED_PIN     GPIO_PIN_6

Event_t recorded[MAX_EVENTS];
uint16_t recorded_count = 0;

volatile bool is_recording = false;
volatile bool is_playing = false;

/* USER CODE BEGIN 0 */

/* Forward declarations (prototypes) for functions used before their definitions.
   Keep inside USER CODE to persist across CubeMX regenerations. */
void SystemClock_Config(void);
static void MX_GPIO_Init(void);

static GPIO_PinState read_input_debounced(GPIO_TypeDef* port, uint16_t pin);
static int8_t get_active_input_index(void);

static void start_recording(void);
static void stop_recording_and_save(void);
static void erase_stored(void);
static void play_stored(void);
static void flash_save_from_ram(void);
static void flash_load_to_ram(void);

/* New helper: erase one flash page at page_addr (device-specific implementation).
   Uses HAL-compatible register ops (works for STM32F1 flash page erase). */
static void flash_erase_page(uint32_t page_addr);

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
  /* Set outputs idle HIGH (per original design) */
  for (int i=0;i<8;i++) HAL_GPIO_WritePin(output_pins[i].port, output_pins[i].pin, GPIO_PIN_SET);
  /* LED idle OFF (active HIGH on PA6) */
  HAL_GPIO_WritePin(LED_PORT, LED_PIN, GPIO_PIN_RESET);

  flash_load_to_ram();
  /* USER CODE END 2 */

  /* Infinite loop */
  uint32_t last_button_release_tick = 0;
  uint32_t last_button_press_tick = 0;
  bool button_was_pressed = false;
  bool long_action_taken = false;
  int8_t current_state = -1;
  uint32_t state_start_tick = 0;

  while (1)
  {
    uint32_t now = HAL_GetTick();

    /* Button handling (polling) */
    GPIO_PinState btn = HAL_GPIO_ReadPin(BUTTON_PORT, BUTTON_PIN);
    if (btn == GPIO_PIN_RESET) {
      /* pressed (active LOW) */
      if (!button_was_pressed) {
        button_was_pressed = true;
        last_button_press_tick = now;
        long_action_taken = false;
      } else {
        uint32_t hold = now - last_button_press_tick;
        /* If user holds long enough to trigger erase */
        if (!long_action_taken && hold >= BUTTON_ERASE_MS) {
          /* Erase stored data */
          erase_stored();
          long_action_taken = true;
        }
        /* Note: start-record (2-3s) handled on release to avoid accidental start on hold */
      }
    } else {
      /* released */
      if (button_was_pressed) {
        uint32_t press_len = now - last_button_press_tick;
        button_was_pressed = false;

        /* If erase was already triggered by hold, ignore further actions on release */
        if (long_action_taken) {
          last_button_release_tick = now;
          continue;
        }

        /* Press between 2000 and 3000 ms -> start recording */
        if (press_len >= BUTTON_START_MIN_MS && press_len <= BUTTON_START_MAX_MS) {
          start_recording();
          last_button_release_tick = now;
          continue;
        }

        /* Very short press (< BUTTON_START_MIN_MS) */
        if (press_len < BUTTON_START_MIN_MS) {
          /* If currently recording, stop & save */
          if (is_recording) {
            stop_recording_and_save();
            last_button_release_tick = now;
            continue;
          }

          /* Not recording: check for double-press to play */
          if ((now - last_button_release_tick) <= BUTTON_DOUBLE_MS) {
            /* double short press detected */
            play_stored();
            last_button_release_tick = 0; /* reset */
            continue;
          }

          /* Otherwise single short press: record the release time to allow double press detection */
          last_button_release_tick = now;
        }

        /* Press between 3000 and BUTTON_ERASE_MS (7000) are ignored by design */
      }
    }

    /* Recording state machine */
    if (is_recording) {
      int8_t active = get_active_input_index();
      if (current_state == -1) {
        current_state = active;
        state_start_tick = now;
      } else if (active != current_state) {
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

/* Debounced read */
static GPIO_PinState read_input_debounced(GPIO_TypeDef* port, uint16_t pin) {
  GPIO_PinState s1 = HAL_GPIO_ReadPin(port, pin);
  HAL_Delay(DEBOUNCE_MS);
  GPIO_PinState s2 = HAL_GPIO_ReadPin(port, pin);
  return (s1 == s2) ? s1 : s2;
}

/* Return active index 0..7 if any input is LOW (reverse logic), -1 otherwise */
static int8_t get_active_input_index(void) {
  for (int i=0;i<8;i++){
    if (read_input_debounced(input_pins[i].port, input_pins[i].pin) == GPIO_PIN_RESET) {
      return (int8_t)i;
    }
  }
  return -1;
}

/* Start recording */
static void start_recording(void) {
  recorded_count = 0;
  is_recording = true;
  /* Turn LED ON (active HIGH PA6) to indicate recording */
  HAL_GPIO_WritePin(LED_PORT, LED_PIN, GPIO_PIN_SET);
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
  /* Turn LED OFF when idle */
  HAL_GPIO_WritePin(LED_PORT, LED_PIN, GPIO_PIN_RESET);
}

/* Erase flash (uses flash_erase_page helper) */
static void erase_stored(void) {
  flash_erase_page(FLASH_STORE_ADDRESS);
  recorded_count = 0;
  /* Ensure LED OFF while idle */
  HAL_GPIO_WritePin(LED_PORT, LED_PIN, GPIO_PIN_RESET);
}

/* Save RAM to flash */
static void flash_save_from_ram(void) {
  /* Erase the page first */
  flash_erase_page(FLASH_STORE_ADDRESS);

  HAL_FLASH_Unlock();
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
  is_playing = true;
  /* Turn LED ON during playback */
  HAL_GPIO_WritePin(LED_PORT, LED_PIN, GPIO_PIN_SET);

  for(uint16_t i=0;i<recorded_count;i++){
    uint16_t idx=recorded[i].pin_index; uint32_t dur=recorded[i].duration;
    if(idx==0xFFFFu){
      /* Pause: set outputs idle (HIGH) */
      for(int j=0;j<8;j++) HAL_GPIO_WritePin(output_pins[j].port,output_pins[j].pin,GPIO_PIN_SET);
      uint32_t start=HAL_GetTick();
      while(HAL_GetTick()-start<dur) { HAL_Delay(10); }
    } else if(idx<8){
      /* Activate the corresponding output (active LOW per original) */
      HAL_GPIO_WritePin(output_pins[idx].port,output_pins[idx].pin,GPIO_PIN_RESET);
      uint32_t start=HAL_GetTick();
      while(HAL_GetTick()-start<dur) { HAL_Delay(10); }
      HAL_GPIO_WritePin(output_pins[idx].port,output_pins[idx].pin,GPIO_PIN_SET);
    }
  }

  is_playing = false;
  /* Turn LED OFF when done */
  HAL_GPIO_WritePin(LED_PORT, LED_PIN, GPIO_PIN_RESET);
}

/* Low-level flash page erase helper for STM32F1.
   Uses HAL unlock/lock and device register sequence to erase one page.
   This avoids dependency on a non-present helper function (FLASH_ErasePage). */
static void flash_erase_page(uint32_t page_addr)
{
  /* Unlock flash for write/erase */
  HAL_FLASH_Unlock();

  /* Clear pending flags (EOP, PGERR, WRPERR) */
  __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_EOP | FLASH_FLAG_PGERR | FLASH_FLAG_WRPERR);

  /* Wait while busy */
  while (FLASH->SR & FLASH_SR_BSY) { /* spin */ }

  /* Enable Page Erase */
  FLASH->CR |= FLASH_CR_PER;

  /* Set page address */
  FLASH->AR = page_addr;

  /* Start erase */
  FLASH->CR |= FLASH_CR_STRT;

  /* Wait for operation to complete */
  while (FLASH->SR & FLASH_SR_BSY) { /* spin */ }

  /* Disable Page Erase bit */
  FLASH->CR &= ~FLASH_CR_PER;

  /* Clear EOP flag */
  __HAL_FLASH_CLEAR_FLAG(FLASH_FLAG_EOP);

  /* Lock flash */
  HAL_FLASH_Lock();
}

/* USER CODE END 4 */

/* CubeMX-generated clock and GPIO init functions remain below.
   Make sure PA6 is configured as a GPIO output (push-pull) in CubeMX so the LED works.
   Do not remove the USER CODE blocks when regenerating. */

/**
  * @brief System Clock Configuration
  *        (CubeMX generated; keep actual content from CubeMX)
  */
void SystemClock_Config(void)
{
  /* CubeMX generated code goes here. If CubeMX provides a different implementation
     replace this stub with the CubeMX-generated SystemClock_Config(). */
}

/**
  * @brief GPIO Initialization Function
  *        (CubeMX generated; keep actual content from CubeMX)
  */
static void MX_GPIO_Init(void)
{
  /* CubeMX generated code goes here. Make sure:
     - PA4 is set to GPIO_Input with Pull-Up
     - PA6 is set to GPIO_Output push-pull (initial level LOW)
     - PA0,PA1,PA2,PA3,PA15,PA11,PA10,PA8 are GPIO_Input Pull-Up
     - PB12,PB13,PB3,PB4,PB6,PB7,PB8,PB9 are GPIO_Output push-pull initial HIGH
     
     If CubeMX already generated MX_GPIO_Init in your project, keep that
     generated function body (rather than this stub).
  */
}

void Error_Handler(void)
{
  __disable_irq();
  while (1)
  {
  }
}

#ifdef  USE_FULL_ASSERT
void assert_failed(uint8_t *file, uint32_t line)
{
  /* User can add his own implementation to report the file name and line number */
}
#endif