
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "fsl_lpspi.h"
#include "fsl_gpio.h"
#include "fsl_debug_console.h"

#include "FreeRTOS.h"
#include "task.h"

#include "tc6.h"
#include "tc6-regs.h"

static volatile bool serviceRequested = false;
static volatile bool readDone = false;
static volatile bool readSuccess = false;
static volatile uint32_t readValue = 0;
static volatile TC6_Error_t lastError = TC6Error_Succeeded;

/* NXP SPI6 -> Microchip TC6 */
bool TC6_CB_OnSpiTransaction(uint8_t instance,
                             uint8_t *tx,
                             uint8_t *rx,
                             uint16_t length,
                             void *tag)
{
    (void)tag;

    if (instance != 0U || tx == NULL ||
        rx == NULL || length == 0U)
    {
        return false;
    }

    lpspi_transfer_t transfer = {
        .txData = tx,
        .rxData = rx,
        .dataSize = length,
        .configFlags = kLPSPI_MasterPcs0|
                   kLPSPI_MasterPcsContinuous
    };

    status_t result =
        LPSPI_MasterTransferBlocking(LPSPI6, &transfer);

    TC6_SpiBufferDone(instance, result == kStatus_Success);
    return true;
}

void TC6_CB_OnNeedService(TC6_t *inst, void *tag)
{
    (void)inst;
    (void)tag;
    serviceRequested = true;
}

void TC6_CB_OnError(TC6_t *inst,
                    TC6_Error_t error,
                    void *tag)
{
    (void)inst;
    (void)tag;
    lastError = error;
}

/* Receive callbacks are placeholders until Ethernet setup. */
void TC6_CB_OnRxEthernetSlice(TC6_t *inst,
                              const uint8_t *data,
                              uint16_t offset,
                              uint16_t length,
                              void *tag)
{
    (void)inst;
    (void)data;
    (void)offset;
    (void)length;
    (void)tag;
}

void TC6_CB_OnRxEthernetPacket(TC6_t *inst,
                               bool success,
                               uint16_t length,
                               uint64_t *timestamp,
                               void *tag)
{
    (void)inst;
    (void)success;
    (void)length;
    (void)timestamp;
    (void)tag;
}



/* Required by tc6-regs.c */
uint32_t TC6Regs_CB_GetTicksMs(void)
{
    return (uint32_t)(xTaskGetTickCount() *
                      portTICK_PERIOD_MS);
}

void TC6Regs_CB_OnEvent(TC6_t *inst,
                        TC6Regs_Event_t event,
                        void *tag)
{
    (void)inst;
    (void)event;
    (void)tag;
}

/* Register-read completion callback */
static void registerReadDone(TC6_t *inst,
                             bool success,
                             uint32_t address,
                             uint32_t value,
                             void *tag,
                             void *globalTag)
{
    (void)inst;
    (void)address;
    (void)tag;
    (void)globalTag;

    readValue = value;
    readSuccess = success;
    readDone = true;
}


/* Read one register and wait for its response */
static bool probeRegister(TC6_t *inst,
                          const char *name,
                          uint32_t address,
                          uint32_t *value)
{
    readDone = false;
    readSuccess = false;
    readValue = 0U;

    if (!TC6_ReadRegister(inst, address, false,
                          registerReadDone, NULL))
    {
        PRINTF("%s: Read could not be queued\r\n", name);
        return false;
    }

    /* No explicit kick needed: TC6_ReadRegister() calls TC6_CB_OnNeedService()
     * when the request is queued, which sets serviceRequested, so the loop
     * below services it even when IRQ_N is deasserted (high). */

    /* Service the TC6 driver until the read completes */
    for (uint32_t i = 0; i < 1000U && !readDone; i++)
    {
        bool irqHigh = GPIO_PinRead(GPIO5, 7U) != 0U;

        if (serviceRequested || !irqHigh)
        {
            serviceRequested = false;
            (void)TC6_Service(inst, irqHigh);
        }

        if (!readDone)
        {
            vTaskDelay(pdMS_TO_TICKS(1));
        }
    }

    if (!readDone || !readSuccess)
    {
        PRINTF("%s: Read failed or timed out\r\n", name);
        return false;
    }

    *value = readValue;
    return true;
}

/* DEVID (MMS10 0x94): MODEL in bits [19:4], REV in bits [3:0] */
#define LAN865X_REG_OA_ID       (0x00000000U)
#define LAN865X_REG_OA_PHYID    (0x00000001U)
#define LAN865X_REG_DEVID       (0x000A0094U)
#define LAN865X_DEVID_MODEL(v)  (((v) >> 4) & 0xFFFFU)
#define LAN865X_DEVID_REV(v)    ((v) & 0xFU)
#define LAN8651_MODEL           (0x8651U)

void LAN8651_Probe(void)
{
    TC6_t *inst = TC6_Init(NULL);

    if (inst == NULL)
    {
        PRINTF("LAN8651: TC6 initialization failed\r\n");
        return;
    }

    uint32_t oaId = 0U;
    uint32_t phyId = 0U;
    uint32_t devId = 0U;

    bool okOaId  = probeRegister(inst, "OA_ID",    LAN865X_REG_OA_ID,    &oaId);
    bool okPhyId = probeRegister(inst, "OA_PHYID", LAN865X_REG_OA_PHYID, &phyId);
    bool okDevId = probeRegister(inst, "DEVID",    LAN865X_REG_DEVID,    &devId);

    bool identified = okOaId && okPhyId && okDevId &&
                      (LAN865X_DEVID_MODEL(devId) == LAN8651_MODEL);

    PRINTF("\r\nLAN8651 ID: OA_ID=0x%08X OA_PHYID=0x%08X DEVID=0x%08X\r\n",
           (unsigned int)oaId,
           (unsigned int)phyId,
           (unsigned int)devId);

    if (identified)
    {
        PRINTF("LAN8651 identified (model 0x%04X, rev %u)\r\n",
               (unsigned int)LAN865X_DEVID_MODEL(devId),
               (unsigned int)LAN865X_DEVID_REV(devId));
    }
    else
    {
        PRINTF("LAN8651 identification FAILED (last TC6 error: %d)\r\n",
               (int)lastError);
    }
}
