#include "myspi.h"
#include "esp_private/periph_ctrl.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_rom_gpio.h"
#include "soc/gpio_sig_map.h"
#include "soc/spi_struct.h"
#include <string.h>


void myspi_init()
{
    periph_module_enable(PERIPH_HSPI_MODULE); //enable HSPI SPI2 peripheral clock
    //SPI setup
    //: SCLK 18, MOSI 19, CS 5, DC 16, RST 23, backlight 4.
    gpio_config_t io = {
        .mode = GPIO_MODE_OUTPUT,
        .pin_bit_mask = (1ULL << 18) | (1ULL << 19) | (1ULL << 5) |
                        (1ULL << 16) | (1ULL << 23) | (1ULL << 4),
    };
    //ESP_ERROR_CHECK(spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO)); for later
    ESP_ERROR_CHECK(gpio_config(&io));

    //SPI2 Signal setup
    esp_rom_gpio_connect_out_signal(18,HSPICLK_OUT_IDX, false, false); //SCLK
    esp_rom_gpio_connect_out_signal(19, HSPID_OUT_IDX, false, false); //MOSI
    //Set idle levels for CS high, DC high, RST high and backlight off for now
    //esp_rom_gpio_connect_out_signal(5, HSPICS0_OUT_IDX, false, false); //CS_IO active low
    gpio_set_level(5, 1);  // CS idle high
    gpio_set_level(16, 1); // DC
    gpio_set_level(23, 1); // RST (pulse low, then high, to reset the panel)
    gpio_set_level(4, 0);  // backlight off for now


    //Setup SPI2
    SPI2.ctrl2.val = 0;
    SPI2.user.usr_miso_highpart = 0;
    SPI2.user.usr_mosi_highpart = 0;
    SPI2.slave.val &= 0;   //For spi_ll_master_init setup

    //Set mode 0 for the master set mode for periheral
    SPI2.pin.ck_idle_edge = 0;  SPI2.user.ck_out_edge = 0;   // mode 0

    //For setting up usr commands
    SPI2.user.usr_command = 0;   // reset default is 1: sends an extra 0x00 byte first
    SPI2.user.usr_addr    = 0;
    SPI2.user.usr_dummy   = 0;

    //For write only half duplex
    SPI2.user.doutdin = 0;  SPI2.user.usr_mosi = 1;  SPI2.user.usr_miso = 0;
     //No hardware chipselect

    SPI2.pin.cs0_dis = 1;  SPI2.pin.cs1_dis = 1;  SPI2.pin.cs2_dis = 1;

    SPI2.clock.clk_equ_sysclk = 0;//if set to fapb above 60MHz, you must set this
    SPI2.clock.clkdiv_pre = 0;//(pre-1) is the prescaler to divide 80Mhz to a slower tick (1-8192)
    SPI2.clock.clkcnt_n   = 3;//(clkcnt_n + 1) sclk lasts n of those ticks, range from 1 to 64
    SPI2.clock.clkcnt_h   = 1;//H sets how many ticks SCLK stays high. At 50% duty that is about n/2
    SPI2.clock.clkcnt_l   = 3;   //Set to n, clkcnt_n is in master mode                // 20 MHz

//     f_sclk = fapb / (pre * n)
        //    = fapb / ((clkdiv_pre + 1) * (clkcnt_n + 1))

    SPI2.slave.trans_inten = 0;//leave SPI interrupts disabled for now   
}

//Part 5 send bytes by polling
static void send_polled(const uint8_t *d, size_t n) // n <= 64 (for 64 bytes)
{
    for(size_t i = 0; i<n; i+=4){
        uint32_t w = 0;
        memcpy(&w, d+i, (n-i) < 4 ? (n-i) : 4);
        SPI2.data_buf[i/4] = w;
    }
    SPI2.mosi_dlen.usr_mosi_dbitlen = n*8 -1;
    SPI2.slave.trans_done=0;
    SPI2.cmd.usr = 1;
    while(!SPI2.slave.trans_done) {}
    SPI2.slave.trans_done = 0;

}

//More phase 5 myspi_cmd an myspi_data
void myspi_cmd(uint8_t cmd) //For stuff like AT
{
    gpio_set_level(5, 0);  // CS low to turn on
    gpio_set_level(16, 0); // DC low = command
    send_polled(&cmd, 1); 
    gpio_set_level(5, 1);  // CS idle high

}

void myspi_data(const uint8_t *d, size_t n)
{
    gpio_set_level(5,0); //cs low to turn on
    gpio_set_level(16,1); //DC high = data
    send_polled(d, n);
    gpio_set_level(5,1); //cs high
}

// void myspi_wait(void) //Make it wait for 10 ms I guess, use esp_handler_timer
// {
//     // esp_timer_handle_t timer0;
//     // esp_timer_create_args_t argTime = {
//     //     name = "Bonny",
//     //     skip_unhandled_events = true;
//     // };
//     // esp_timer_create(argTime, timer0);
//     // esp_timer_start_once(timer0, 10000); //10000 us = 10 ms
//     // esp_timer_stop();
// }

