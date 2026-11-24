#include <assert.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_st7789.h"

#define LCD_HOST SPI2_HOST
#define H_RES 135
#define V_RES 240
#define ROWS 10 //rows per draw call; V_RES must divide evenly

#define BAR_W 8
#define BAR_PITCH 10
#define NCH 13

extern uint16_t dev_count[14]; //defined in scan.c


static SemaphoreHandle_t done; //given when a color transfer finishes
static esp_lcd_panel_handle_t panel; //file level, so bar task can use it
static uint16_t *col; //one bar column, DMA-capable mem




//DEMO stuff changes

static void fill(esp_lcd_panel_handle_t p, uint16_t *buf, uint16_t color)
{
    for(int i = 0; i < H_RES * ROWS; i++) buf[i] = color;
    for(int y = 0; y < V_RES; y+=ROWS)
        esp_lcd_panel_draw_bitmap(p, 0, y, H_RES, y+ROWS, buf); //end is exclusive
}

void display_test(void)
{
    gpio_config_t bk = {.mode = GPIO_MODE_OUTPUT, .pin_bit_mask = 1ULL << 4 };
    ESP_ERROR_CHECK(gpio_config(&bk));

    spi_bus_config_t bus = {
        .sclk_io_num = 18, .mosi_io_num = 19, .miso_io_num = -1,
        .quadwp_io_num = -1, .quadhd_io_num = -1,
        .max_transfer_sz = H_RES * ROWS * 2,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO));

     esp_lcd_panel_io_handle_t io;
    esp_lcd_panel_io_spi_config_t io_cfg = {
        .dc_gpio_num = 16, .cs_gpio_num = 5, .pclk_hz = 20 * 1000 * 1000,
        .lcd_cmd_bits = 8, .lcd_param_bits = 8, .spi_mode = 0, .trans_queue_depth = 10,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(LCD_HOST, &io_cfg, &io));

    esp_lcd_panel_handle_t panel;
    esp_lcd_panel_dev_config_t dev = {
        .reset_gpio_num = 23, .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB, .bits_per_pixel = 16,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(io, &dev, &panel));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_invert_color(panel, true));   // try without if colors look right
    ESP_ERROR_CHECK(esp_lcd_panel_set_gap(panel, 52, 40));      // 135x240 offset, adjust if shifted
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel, true));
    gpio_set_level(4, 1);                                       // backlight; try 0 if dark

    uint16_t *buf = heap_caps_malloc(H_RES * ROWS * 2, MALLOC_CAP_DMA);
    assert(buf);
    fill(panel, buf, __builtin_bswap16(0xF800));   // red
    vTaskDelay(pdMS_TO_TICKS(1000));
    fill(panel, buf, __builtin_bswap16(0x07E0));   // green
    vTaskDelay(pdMS_TO_TICKS(1000));
    fill(panel, buf, __builtin_bswap16(0x001F)); //blue
}