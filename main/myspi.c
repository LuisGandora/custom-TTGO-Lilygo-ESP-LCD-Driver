#include "myspi.h"
#include "esp_private/periph_ctrl.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"          // SPI2_HOST
#include "esp_rom_gpio.h"
#include "soc/gpio_sig_map.h"
#include "soc/spi_struct.h"
#include "soc/spi_reg.h"                // SPI_AHBM_RST, SPI_AHBM_FIFO_RST
#include "soc/dport_reg.h"
#include "esp_rom_lldesc.h"
#include "esp_intr_alloc.h"
#include "esp_attr.h"                   // IRAM_ATTR
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <string.h>
#include <stdbool.h>

//Now allocate the ISR
static intr_handle_t intr;
static SemaphoreHandle_t spi_done;
static volatile bool busy;
static lldesc_t desc; //static = internal DRAM so DMAcapapble one is enough for <= 4092 bytes

static void IRAM_ATTR spi2_isr(void *arg)
{
    BaseType_t woken = pdFALSE;
    SPI2.slave.trans_inten = 0; //one-shot so polled transfers dont trigger
    SPI2.slave.trans_done = 0; //clear flag or interrupt re-fires
    xSemaphoreGiveFromISR(spi_done, &woken);
    if(woken) portYIELD_FROM_ISR();
}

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

    //Added, for DMA setup
    DPORT_SET_PERI_REG_MASK(DPORT_PERIP_CLK_EN_REG, DPORT_SPI_DMA_CLK_EN);
    DPORT_SET_PERI_REG_MASK(DPORT_PERIP_RST_EN_REG, DPORT_SPI_DMA_RST);
    DPORT_CLEAR_PERI_REG_MASK(DPORT_PERIP_RST_EN_REG, DPORT_SPI_DMA_RST);
    DPORT_SET_PERI_REG_BITS(DPORT_SPI_DMA_CHAN_SEL_REG, 3, 1, SPI2_HOST * 2); //DMA channel 1

    //InterruptL: semaphore first, then the ISR enabled per DMA transfer
    spi_done = xSemaphoreCreateBinary();
    ESP_ERROR_CHECK(esp_intr_alloc(ETS_SPI2_INTR_SOURCE, ESP_INTR_FLAG_IRAM, spi2_isr, NULL, &intr));
    SPI2.slave.trans_inten = 0; //Enable the done interrupt

}

//Block until the DMA transfer in flight has finished then release CS
void myspi_wait(void)
{
    if(!busy) return;
    xSemaphoreTake(spi_done, portMAX_DELAY);
    gpio_set_level(5,1); //CS high ony after the last bit left
    busy = false;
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
    myspi_wait();//New wait for DMA transfers
    gpio_set_level(5, 0);  // CS low to turn on
    gpio_set_level(16, 0); // DC low = command
    send_polled(&cmd, 1); 
    gpio_set_level(5, 1);  // CS idle high

}

void myspi_data(const uint8_t *d, size_t n)
{
    myspi_wait();
    gpio_set_level(5,0); //cs low to turn on
    gpio_set_level(16,1); //DC high = data
    send_polled(d, n);
    gpio_set_level(5,1); //cs high
}


//New fucntion for DMA setup
void myspi_pixels(const void *buf, size_t bytes) //Bytes in multipls of 4 <= 4092
{
    myspi_wait();
    desc.size = desc.length = bytes;
    desc.offset = 0; desc.sosf = 0;
    desc.eof = 1; desc.owner = 1; // last descriptor, hardware owns it
    desc.buf = buf; desc.empty = 0; //no next descriptor

    gpio_set_level(5,0); //CS low
    gpio_set_level(16,1); //DC high - data

    SPI2.dma_conf.val |= (SPI_AHBM_RST | SPI_AHBM_FIFO_RST);
    SPI2.dma_conf.val &= ~(SPI_AHBM_RST | SPI_AHBM_FIFO_RST);
    SPI2.dma_conf.out_rst = 1; SPI2.dma_conf.out_rst = 0;
    SPI2.dma_out_link.addr = (uint32_t)&desc & 0xFFFFF;
    SPI2.dma_out_link.start = 1;

    SPI2.mosi_dlen.usr_mosi_dbitlen = bytes * 8-1;
    SPI2.slave.trans_done = 0;

    //Normal method
    // SPI2.cmd.usr = 1;
    // while(!SPI2.slave.trans_done) {}
    // SPI2.slave.trans_done = 0;
    // gpio_set_level(5,1); //CS high

    //Interrupt method
    SPI2.slave.trans_inten = 1; // interrupt at the end of this transfer 
    busy = true;
    SPI2.cmd.usr = 1; //start: ISR fires when done
}


