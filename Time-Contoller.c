/* USER CODE BEGIN Header */
/**
  ******************************************************************************
  * @file           : main.c
  * @brief          : Main program body
  ******************************************************************************
  * @attention
  *
  * Copyright (c) 2025 STMicroelectronics.
  * All rights reserved.
  *
  * This software is licensed under terms that can be found in the LICENSE file
  * in the root directory of this software component.
  * If no LICENSE file comes with this software, it is provided AS-IS.
  *
  ******************************************************************************
  */
/* USER CODE END Header */
/* Includes ------------------------------------------------------------------*/
#include "main.h"

/* Private includes ----------------------------------------------------------*/
/* USER CODE BEGIN Includes */

/* USER CODE END Includes */

/* Private typedef -----------------------------------------------------------*/
/* USER CODE BEGIN PTD */

/* USER CODE END PTD */

/* Private define ------------------------------------------------------------*/
/* USER CODE BEGIN PD */

/* USER CODE END PD */

/* Private macro -------------------------------------------------------------*/
/* USER CODE BEGIN PM */

/* USER CODE END PM */

/* Private variables ---------------------------------------------------------*/

/* USER CODE BEGIN PV */
/* ========= قرار بدی داخل بخش USER CODE در main.c (CubeIDE generated project) ========= */

#include "main.h"
#include <stdint.h>
#include <string.h>

/* ---------- پین مپ (در صورت تغییر، اینتعریف‌ها رو عوض کن) ---------- */
#define BTN_SEL1_PIN      GPIO_PIN_1  // PA0 -> 6h
#define BTN_SEL2_PIN      GPIO_PIN_2  // PA1 -> 8h
#define BTN_SEL3_PIN      GPIO_PIN_3  // PA2 -> 10h
#define BTN_SEL4_PIN      GPIO_PIN_4  // PA3 -> 12h
#define BTN_REPEAT_PIN    GPIO_PIN_5  // PA4
#define BTN_MODE_PIN      GPIO_PIN_6  // PA5
#define BTN_START_PIN     GPIO_PIN_7  // PA6
#define BTN_PORT          GPIOA

#define RELAY_PORT        GPIOB
#define RELAY_PIN         GPIO_PIN_1  // drive transistor base via resistor

#define BUZZER_PORT       GPIOB
#define BUZZER_PIN        GPIO_PIN_2  // active buzzer

#define LED_STATUS_PORT   GPIOB
#define LED_STATUS_PIN    GPIO_PIN_3  // steady when relay on

#define LED_VAR_PORT      GPIOB
#define LED_VAR_PIN       GPIO_PIN_4  // variable-interval blink

/* ---------- پارامترها ---------- */
static volatile uint32_t remaining_seconds = 0; // زمان باقیمانده تایمر (s)
static volatile uint8_t timer_running = 0;
static volatile uint8_t relay_on_flag = 0; // وضعیت فیزیکی رله (0=off,1=on)
static uint8_t repeat_daily = 0; // 0: once, 1: daily repeat
static uint8_t mode_timer = 1; // 1=Timer Mode, 0=Permanent Mode
static uint32_t selected_hours = 6; // default selection
static uint8_t hours_elapsed = 0;
static uint32_t next_start_remaining = 0; // برای زمان مانده تا استارت بعدی (repeat)

/* debounce */
#define DEBOUNCE_MS 80
static uint32_t last_btn_ts[8] = {0};

/* Buzzer engine (non-blocking) */
typedef struct {
    uint8_t total_beeps;
    uint8_t beeps_done;
    uint32_t on_ms;
    uint32_t off_ms;
    uint8_t active;
    uint8_t state; // 0 off,1 on
    uint32_t next_toggle;
} buzzer_t;
static buzzer_t buzzer = {0};

static void buzzer_start(uint8_t count, uint32_t on_ms, uint32_t off_ms) {
    buzzer.total_beeps = count;
    buzzer.beeps_done = 0;
    buzzer.on_ms = on_ms;
    buzzer.off_ms = off_ms;
    buzzer.active = 1;
    buzzer.state = 0;
    buzzer.next_toggle = HAL_GetTick() + 5;
}
static void buzzer_service(void) {
    if (!buzzer.active) return;
    uint32_t now = HAL_GetTick();
    if (buzzer.state == 0) {
        if (now >= buzzer.next_toggle) {
            if (buzzer.beeps_done < buzzer.total_beeps) {
                HAL_GPIO_WritePin(BUZZER_PORT, BUZZER_PIN, GPIO_PIN_SET);
                buzzer.state = 1;
                buzzer.next_toggle = now + buzzer.on_ms;
            } else {
                buzzer.active = 0;
                HAL_GPIO_WritePin(BUZZER_PORT, BUZZER_PIN, GPIO_PIN_RESET);
            }
        }
    } else {
        if (now >= buzzer.next_toggle) {
            HAL_GPIO_WritePin(BUZZER_PORT, BUZZER_PIN, GPIO_PIN_RESET);
            buzzer.state = 0;
            buzzer.beeps_done++;
            buzzer.next_toggle = now + buzzer.off_ms;
        }
    }
}

/* helper: read button with debounce (active LOW - pullup enabled) */
static uint8_t read_btn(GPIO_TypeDef* port, uint16_t pin, uint32_t idx) {
    uint32_t now = HAL_GetTick();
    if (HAL_GPIO_ReadPin(port, pin) == GPIO_PIN_RESET) { // pressed
        if (now - last_btn_ts[idx] > DEBOUNCE_MS) {
            last_btn_ts[idx] = now;
            return 1;
        }
    }
    return 0;
}

/* relay control (note: actual coil driving must be via transistor outside MCU) */
static void relay_hw_on(void) {
    HAL_GPIO_WritePin(RELAY_PORT, RELAY_PIN, GPIO_PIN_SET);
    relay_on_flag = 1;
    HAL_GPIO_WritePin(LED_STATUS_PORT, LED_STATUS_PIN, GPIO_PIN_SET);
}
static void relay_hw_off(void) {
    HAL_GPIO_WritePin(RELAY_PORT, RELAY_PIN, GPIO_PIN_RESET);
    relay_on_flag = 0;
    HAL_GPIO_WritePin(LED_STATUS_PORT, LED_STATUS_PIN, GPIO_PIN_RESET);
}

/* start/stop timer */
static void start_timer(uint32_t hours) {
    if (hours == 0) return;
    remaining_seconds = hours * 3600UL;
    timer_running = 1;
    hours_elapsed = 0;
    // schedule first hour mark after 1 hour
    // record next_start_remaining only used for repeat-wait later
    relay_hw_on();
    buzzer_start(1, 300, 100); // start beep
}
static void stop_timer(void) {
    timer_running = 0;
    remaining_seconds = 0;
    relay_hw_off();
    buzzer_start(2, 500, 200); // stop beep
}

/* compute variable blink interval from seconds remaining
   formula: interval_ms = (remaining_seconds * 1000) / 3600
   cap min 100 ms to avoid insane blink speed */
static uint32_t compute_var_interval_ms(uint32_t seconds) {
    if (seconds == 0) return 100;
    uint64_t val = (uint64_t)seconds * 1000ULL;
    val = val / 3600ULL; // hours->ms
    if (val < 100) return 100;
    return (uint32_t)val;
}

/* Hourly beep: called when an hour boundary is passed (hours_elapsed incremented)
   we beep short pattern: beep_count = hours_elapsed (but cap to e.g., 10) */
static void hour_beep_pattern(uint8_t hours_done) {
    uint8_t count = hours_done;
    if (count == 0) return;
    if (count > 10) count = 10;
    buzzer_start(count, 160, 140);
}

/* MAIN SERVICE: call inside main loop */
void app_service(void) {
    static uint32_t last_sec_tick = 0;
    static uint32_t last_var_blink = 0;
    static uint8_t var_led_state = 0;
    uint32_t now = HAL_GetTick();

    /* 1) poll selection buttons (instant set selected_hours, no auto-start) */
    if (read_btn(BTN_PORT, BTN_SEL1_PIN, 0)) { selected_hours = 6; /* optional feedback */ }
    if (read_btn(BTN_PORT, BTN_SEL2_PIN, 1)) { selected_hours = 8; }
    if (read_btn(BTN_PORT, BTN_SEL3_PIN, 2)) { selected_hours = 10; }
    if (read_btn(BTN_PORT, BTN_SEL4_PIN, 3)) { selected_hours = 12; }

    /* 2) repeat toggle */
    if (read_btn(BTN_PORT, BTN_REPEAT_PIN, 4)) {
        repeat_daily ^= 1;
        // short beep to indicate toggle
        buzzer_start( (repeat_daily?1:2), 120, 100 );
    }

    /* 3) mode toggle (Timer Mode / Permanent Mode) */
    if (read_btn(BTN_PORT, BTN_MODE_PIN, 5)) {
        mode_timer ^= 1;
        // beep to indicate mode (1 beep = timer, 2 beep = permanent)
        buzzer_start( mode_timer?1:2, 200, 150 );
    }

    /* 4) Start/Stop behavior:
       - If Timer Mode: BTN_START starts the timer with selected_hours (if not already running).
         If running => BTN_START stops timer (manual stop).
       - If Permanent Mode: BTN_START toggles relay ON/OFF (and sets relay_on_flag).
    */
    if (read_btn(BTN_PORT, BTN_START_PIN, 6)) {
        if (mode_timer) {
            if (!timer_running) {
                start_timer(selected_hours);
            } else {
                // manual stop
                stop_timer();
                // if repeat mode on, schedule next start in 24h
                if (repeat_daily) {
                    next_start_remaining = 24UL*3600UL;
                }
            }
        } else {
            // permanent toggle
            if (relay_on_flag) {
                relay_hw_off();
                buzzer_start(1, 300, 100);
            } else {
                relay_hw_on();
                buzzer_start(1, 200, 100);
            }
        }
    }

    /* 5) second tick handling for timer countdown */
    if (now - last_sec_tick >= 1000) {
        last_sec_tick += 1000;
        if (timer_running && remaining_seconds > 0) {
            remaining_seconds--;
            // detect hour boundary: when remaining_seconds decreased such that
            // hours_elapsed should increment.
            // We track hours_elapsed as number of full hours passed since start:
            // initial hours = total_hours, when remaining drops below (total_hours - hours_elapsed - 1)*3600 -> hour_elapsed++
            // Simpler approach: compute hours_done = initial_hours - (remaining_seconds/3600) - 1? To avoid storing initial_hours, track timestamps:
            static uint32_t prev_remaining_checkpoint = 0xFFFFFFFF;
            // We'll detect when remaining_seconds % 3600 == 0 -> an hour passed
            if ( (remaining_seconds % 3600) == 0 ) {
                hours_elapsed++;
                hour_beep_pattern(hours_elapsed);
            }
            if (remaining_seconds == 0) {
                // timer finished
                stop_timer();
                if (repeat_daily) {
                    next_start_remaining = 24UL*3600UL; // wait 24h then auto-start
                }
            }
        } else if (!timer_running && repeat_daily && next_start_remaining > 0) {
            // waiting for next auto-start (repeat mode)
            next_start_remaining--;
            if (next_start_remaining == 0) {
                // start again
                start_timer(selected_hours);
            }
        }
    }

    /* 6) buzzer service */
    buzzer_service();

    /* 7) variable LED blink behavior:
       - If timer running: blink based on remaining_seconds
       - Else if waiting for repeat start (next_start_remaining>0): blink based on next_start_remaining
       - Else LED_VAR off
    */
    uint32_t interval_ms = 0;
    if (timer_running) {
        interval_ms = compute_var_interval_ms(remaining_seconds);
    } else if (!timer_running && repeat_daily && next_start_remaining > 0) {
        interval_ms = compute_var_interval_ms(next_start_remaining);
    } else {
        // off
        HAL_GPIO_WritePin(LED_VAR_PORT, LED_VAR_PIN, GPIO_PIN_RESET);
        last_var_blink = now;
        return;
    }
    // toggle LED_VAR at half period or full? We'll toggle each interval_ms to create gaps:
    if (now - last_var_blink >= interval_ms) {
        last_var_blink = now;
        var_led_state = !var_led_state;
        HAL_GPIO_WritePin(LED_VAR_PORT, LED_VAR_PIN, var_led_state?GPIO_PIN_SET:GPIO_PIN_RESET);
    }
}

/* ========= جایگزین کردن در main loop =========
   در main() بعد از MX_GPIO_Init() و سایر init ها، در while(1) فقط صدا بزن:
   while(1) {
      app_service();
      HAL_Delay(5);
   }
   ========================================================================= */


/* USER CODE END PV */

/* Private function prototypes -----------------------------------------------*/
void SystemClock_Config(void);
static void MX_GPIO_Init(void);
/* USER CODE BEGIN PFP */

/* USER CODE END PFP */

/* Private user code ---------------------------------------------------------*/
/* USER CODE BEGIN 0 */

/* USER CODE END 0 */

/**
  * @brief  The application entry point.
  * @retval int
  */
int main(void)
{

  /* USER CODE BEGIN 1 */

  /* USER CODE END 1 */

  /* MCU Configuration--------------------------------------------------------*/

  /* Reset of all peripherals, Initializes the Flash interface and the Systick. */
  HAL_Init();

  /* USER CODE BEGIN Init */

  /* USER CODE END Init */

  /* Configure the system clock */
  SystemClock_Config();

  /* USER CODE BEGIN SysInit */

  /* USER CODE END SysInit */

  /* Initialize all configured peripherals */
  MX_GPIO_Init();
  /* USER CODE BEGIN 2 */
  HAL_GPIO_WritePin(RELAY_PORT, RELAY_PIN, GPIO_PIN_RESET);
  HAL_GPIO_WritePin(BUZZER_PORT, BUZZER_PIN, GPIO_PIN_RESET);
  HAL_GPIO_WritePin(LED_STATUS_PORT, LED_STATUS_PIN, GPIO_PIN_RESET);
  HAL_GPIO_WritePin(LED_VAR_PORT, LED_VAR_PIN, GPIO_PIN_RESET);
  /* USER CODE END 2 */

  /* Infinite loop */
  /* USER CODE BEGIN WHILE */
  while (1)
  {
    /* USER CODE END WHILE */

    /* USER CODE BEGIN 3 */
	  /* USER CODE BEGIN WHILE */
	  app_service();
	  /* USER CODE END WHILE */
	  /* USER CODE BEGIN 3 */
	  HAL_Delay(5);
  }
  /* USER CODE END 3 */
}

/**
  * @brief System Clock Configuration
  * @retval None
  */
void SystemClock_Config(void)
{
  RCC_OscInitTypeDef RCC_OscInitStruct = {0};
  RCC_ClkInitTypeDef RCC_ClkInitStruct = {0};

  /** Initializes the RCC Oscillators according to the specified parameters
  * in the RCC_OscInitTypeDef structure.
  */
  RCC_OscInitStruct.OscillatorType = RCC_OSCILLATORTYPE_HSE;
  RCC_OscInitStruct.HSEState = RCC_HSE_ON;
  RCC_OscInitStruct.HSEPredivValue = RCC_HSE_PREDIV_DIV1;
  RCC_OscInitStruct.HSIState = RCC_HSI_ON;
  RCC_OscInitStruct.PLL.PLLState = RCC_PLL_ON;
  RCC_OscInitStruct.PLL.PLLSource = RCC_PLLSOURCE_HSE;
  RCC_OscInitStruct.PLL.PLLMUL = RCC_PLL_MUL2;
  if (HAL_RCC_OscConfig(&RCC_OscInitStruct) != HAL_OK)
  {
    Error_Handler();
  }

  /** Initializes the CPU, AHB and APB buses clocks
  */
  RCC_ClkInitStruct.ClockType = RCC_CLOCKTYPE_HCLK|RCC_CLOCKTYPE_SYSCLK
                              |RCC_CLOCKTYPE_PCLK1|RCC_CLOCKTYPE_PCLK2;
  RCC_ClkInitStruct.SYSCLKSource = RCC_SYSCLKSOURCE_PLLCLK;
  RCC_ClkInitStruct.AHBCLKDivider = RCC_SYSCLK_DIV1;
  RCC_ClkInitStruct.APB1CLKDivider = RCC_HCLK_DIV1;
  RCC_ClkInitStruct.APB2CLKDivider = RCC_HCLK_DIV1;

  if (HAL_RCC_ClockConfig(&RCC_ClkInitStruct, FLASH_LATENCY_0) != HAL_OK)
  {
    Error_Handler();
  }
}

/**
  * @brief GPIO Initialization Function
  * @param None
  * @retval None
  */
static void MX_GPIO_Init(void)
{
  GPIO_InitTypeDef GPIO_InitStruct = {0};
  /* USER CODE BEGIN MX_GPIO_Init_1 */

  /* USER CODE END MX_GPIO_Init_1 */

  /* GPIO Ports Clock Enable */
  __HAL_RCC_GPIOD_CLK_ENABLE();
  __HAL_RCC_GPIOA_CLK_ENABLE();
  __HAL_RCC_GPIOB_CLK_ENABLE();

  /*Configure GPIO pin Output Level */
  HAL_GPIO_WritePin(GPIOB, GPIO_PIN_1|GPIO_PIN_2|GPIO_PIN_3|GPIO_PIN_4, GPIO_PIN_RESET);

  /*Configure GPIO pins : PA1 PA2 PA3 PA4
                           PA5 PA6 PA7 */
  GPIO_InitStruct.Pin = GPIO_PIN_1|GPIO_PIN_2|GPIO_PIN_3|GPIO_PIN_4
                          |GPIO_PIN_5|GPIO_PIN_6|GPIO_PIN_7;
  GPIO_InitStruct.Mode = GPIO_MODE_INPUT;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  HAL_GPIO_Init(GPIOA, &GPIO_InitStruct);

  /*Configure GPIO pins : PB1 PB2 PB3 PB4 */
  GPIO_InitStruct.Pin = GPIO_PIN_1|GPIO_PIN_2|GPIO_PIN_3|GPIO_PIN_4;
  GPIO_InitStruct.Mode = GPIO_MODE_OUTPUT_PP;
  GPIO_InitStruct.Pull = GPIO_NOPULL;
  GPIO_InitStruct.Speed = GPIO_SPEED_FREQ_LOW;
  HAL_GPIO_Init(GPIOB, &GPIO_InitStruct);

  /* USER CODE BEGIN MX_GPIO_Init_2 */

  /* USER CODE END MX_GPIO_Init_2 */
}

/* USER CODE BEGIN 4 */

/* USER CODE END 4 */

/**
  * @brief  This function is executed in case of error occurrence.
  * @retval None
  */
void Error_Handler(void)
{
  /* USER CODE BEGIN Error_Handler_Debug */
  /* User can add his own implementation to report the HAL error return state */
  __disable_irq();
  while (1)
  {
  }
  /* USER CODE END Error_Handler_Debug */
}
#ifdef USE_FULL_ASSERT
/**
  * @brief  Reports the name of the source file and the source line number
  *         where the assert_param error has occurred.
  * @param  file: pointer to the source file name
  * @param  line: assert_param error line source number
  * @retval None
  */
void assert_failed(uint8_t *file, uint32_t line)
{
  /* USER CODE BEGIN 6 */
  /* User can add his own implementation to report the file name and line number,
     ex: printf("Wrong parameters value: file %s on line %d\r\n", file, line) */
  /* USER CODE END 6 */
}
#endif /* USE_FULL_ASSERT */
