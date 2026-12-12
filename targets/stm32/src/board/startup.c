/*
 * Startup code for STM32F407VET6 (Cortex-M4F).
 * Vector table layout follows the STM32F40_41xxx interrupt map.
 */

extern unsigned long _sidata;
extern unsigned long _sdata;
extern unsigned long _edata;
extern unsigned long _sbss;
extern unsigned long _ebss;
extern unsigned long _sccmram;
extern unsigned long _eccmram;
extern unsigned long _estack;
extern unsigned long __ctors_start__;
extern unsigned long __ctors_end__;

extern int main(void);

/*
 * C++ static-init glue normally lives in crtbegin, which -nostartfiles omits.
 * It is passed to __cxa_atexit for globals with non-trivial destructors; no
 * exit() ever runs here, but the reference has to resolve at link time.
 */
__attribute__((visibility("hidden")))
void *__dso_handle = 0;

void Reset_Handler(void);
void Default_Handler(void);

/* Core interrupt vectors */
void NMI_Handler                  (void);
void HardFault_Handler            (void);
void MemManage_Handler            (void);
void BusFault_Handler             (void);
void UsageFault_Handler           (void);
void SVC_Handler                  (void);
void DebugMon_Handler             (void);
void PendSV_Handler               (void);
void SysTick_Handler              (void);

/* External interrupts */
void WWDG_IRQHandler              (void);
void PVD_IRQHandler               (void);
void TAMP_STAMP_IRQHandler        (void);
void RTC_WKUP_IRQHandler          (void);
void FLASH_IRQHandler             (void);
void RCC_IRQHandler               (void);
void EXTI0_IRQHandler             (void);
void EXTI1_IRQHandler             (void);
void EXTI2_IRQHandler             (void);
void EXTI3_IRQHandler             (void);
void EXTI4_IRQHandler             (void);
void DMA1_Stream0_IRQHandler      (void);
void DMA1_Stream1_IRQHandler      (void);
void DMA1_Stream2_IRQHandler      (void);
void DMA1_Stream3_IRQHandler      (void);
void DMA1_Stream4_IRQHandler      (void);
void DMA1_Stream5_IRQHandler      (void);
void DMA1_Stream6_IRQHandler      (void);
void ADC_IRQHandler               (void);
void CAN1_TX_IRQHandler           (void);
void CAN1_RX0_IRQHandler          (void);
void CAN1_RX1_IRQHandler          (void);
void CAN1_SCE_IRQHandler          (void);
void EXTI9_5_IRQHandler           (void);
void TIM1_BRK_TIM9_IRQHandler     (void);
void TIM1_UP_TIM10_IRQHandler     (void);
void TIM1_TRG_COM_TIM11_IRQHandler(void);
void TIM1_CC_IRQHandler           (void);
void TIM2_IRQHandler              (void);
void TIM3_IRQHandler              (void);
void TIM4_IRQHandler              (void);
void I2C1_EV_IRQHandler           (void);
void I2C1_ER_IRQHandler           (void);
void I2C2_EV_IRQHandler           (void);
void I2C2_ER_IRQHandler           (void);
void SPI1_IRQHandler              (void);
void SPI2_IRQHandler              (void);
void USART1_IRQHandler            (void);
void USART2_IRQHandler            (void);
void USART3_IRQHandler            (void);
void EXTI15_10_IRQHandler         (void);
void RTC_Alarm_IRQHandler         (void);
void OTG_FS_WKUP_IRQHandler       (void);
void TIM8_BRK_TIM12_IRQHandler    (void);
void TIM8_UP_TIM13_IRQHandler     (void);
void TIM8_TRG_COM_TIM14_IRQHandler(void);
void TIM8_CC_IRQHandler           (void);
void DMA1_Stream7_IRQHandler      (void);
void FSMC_IRQHandler              (void);
void SDIO_IRQHandler              (void);
void TIM5_IRQHandler              (void);
void SPI3_IRQHandler              (void);
void UART4_IRQHandler             (void);
void UART5_IRQHandler             (void);
void TIM6_DAC_IRQHandler          (void);
void TIM7_IRQHandler              (void);
void DMA2_Stream0_IRQHandler      (void);
void DMA2_Stream1_IRQHandler      (void);
void DMA2_Stream2_IRQHandler      (void);
void DMA2_Stream3_IRQHandler      (void);
void DMA2_Stream4_IRQHandler      (void);
void ETH_IRQHandler               (void);
void ETH_WKUP_IRQHandler          (void);
void CAN2_TX_IRQHandler           (void);
void CAN2_RX0_IRQHandler          (void);
void CAN2_RX1_IRQHandler          (void);
void CAN2_SCE_IRQHandler          (void);
void OTG_FS_IRQHandler            (void);
void DMA2_Stream5_IRQHandler      (void);
void DMA2_Stream6_IRQHandler      (void);
void DMA2_Stream7_IRQHandler      (void);
void USART6_IRQHandler            (void);
void I2C3_EV_IRQHandler           (void);
void I2C3_ER_IRQHandler           (void);
void OTG_HS_EP1_OUT_IRQHandler    (void);
void OTG_HS_EP1_IN_IRQHandler     (void);
void OTG_HS_WKUP_IRQHandler       (void);
void OTG_HS_IRQHandler            (void);
void DCMI_IRQHandler              (void);
void CRYP_IRQHandler              (void);
void HASH_RNG_IRQHandler          (void);
void FPU_IRQHandler               (void);

typedef void (*const intfunc)(void);

__attribute__((used))
__attribute__((section(".isr_vector")))
void (*const g_pfnVectors[])(void) =
{
  (intfunc)((unsigned long)&_estack),
  Reset_Handler,
  NMI_Handler,
  HardFault_Handler,
  MemManage_Handler,
  BusFault_Handler,
  UsageFault_Handler,
  0,
  0,
  0,
  0,
  SVC_Handler,
  DebugMon_Handler,
  0,
  PendSV_Handler,
  SysTick_Handler,

  WWDG_IRQHandler,
  PVD_IRQHandler,
  TAMP_STAMP_IRQHandler,
  RTC_WKUP_IRQHandler,
  FLASH_IRQHandler,
  RCC_IRQHandler,
  EXTI0_IRQHandler,
  EXTI1_IRQHandler,
  EXTI2_IRQHandler,
  EXTI3_IRQHandler,
  EXTI4_IRQHandler,
  DMA1_Stream0_IRQHandler,
  DMA1_Stream1_IRQHandler,
  DMA1_Stream2_IRQHandler,
  DMA1_Stream3_IRQHandler,
  DMA1_Stream4_IRQHandler,
  DMA1_Stream5_IRQHandler,
  DMA1_Stream6_IRQHandler,
  ADC_IRQHandler,
  CAN1_TX_IRQHandler,
  CAN1_RX0_IRQHandler,
  CAN1_RX1_IRQHandler,
  CAN1_SCE_IRQHandler,
  EXTI9_5_IRQHandler,
  TIM1_BRK_TIM9_IRQHandler,
  TIM1_UP_TIM10_IRQHandler,
  TIM1_TRG_COM_TIM11_IRQHandler,
  TIM1_CC_IRQHandler,
  TIM2_IRQHandler,
  TIM3_IRQHandler,
  TIM4_IRQHandler,
  I2C1_EV_IRQHandler,
  I2C1_ER_IRQHandler,
  I2C2_EV_IRQHandler,
  I2C2_ER_IRQHandler,
  SPI1_IRQHandler,
  SPI2_IRQHandler,
  USART1_IRQHandler,
  USART2_IRQHandler,
  USART3_IRQHandler,
  EXTI15_10_IRQHandler,
  RTC_Alarm_IRQHandler,
  OTG_FS_WKUP_IRQHandler,
  TIM8_BRK_TIM12_IRQHandler,
  TIM8_UP_TIM13_IRQHandler,
  TIM8_TRG_COM_TIM14_IRQHandler,
  TIM8_CC_IRQHandler,
  DMA1_Stream7_IRQHandler,
  FSMC_IRQHandler,
  SDIO_IRQHandler,
  TIM5_IRQHandler,
  SPI3_IRQHandler,
  UART4_IRQHandler,
  UART5_IRQHandler,
  TIM6_DAC_IRQHandler,
  TIM7_IRQHandler,
  DMA2_Stream0_IRQHandler,
  DMA2_Stream1_IRQHandler,
  DMA2_Stream2_IRQHandler,
  DMA2_Stream3_IRQHandler,
  DMA2_Stream4_IRQHandler,
  ETH_IRQHandler,
  ETH_WKUP_IRQHandler,
  CAN2_TX_IRQHandler,
  CAN2_RX0_IRQHandler,
  CAN2_RX1_IRQHandler,
  CAN2_SCE_IRQHandler,
  OTG_FS_IRQHandler,
  DMA2_Stream5_IRQHandler,
  DMA2_Stream6_IRQHandler,
  DMA2_Stream7_IRQHandler,
  USART6_IRQHandler,
  I2C3_EV_IRQHandler,
  I2C3_ER_IRQHandler,
  OTG_HS_EP1_OUT_IRQHandler,
  OTG_HS_EP1_IN_IRQHandler,
  OTG_HS_WKUP_IRQHandler,
  OTG_HS_IRQHandler,
  DCMI_IRQHandler,
  CRYP_IRQHandler,
  HASH_RNG_IRQHandler,
  FPU_IRQHandler
};

void Reset_Handler(void)
{
  unsigned long *src = &_sidata;
  unsigned long *dst;

  for (dst = &_sdata; dst < &_edata; )
    *dst++ = *src++;

  for (dst = &_sbss; dst < &_ebss; )
    *dst++ = 0;

  for (dst = &_sccmram; dst < &_eccmram; )
    *dst++ = 0;

  for (unsigned long *ctor = &__ctors_start__; ctor < &__ctors_end__; )
    ((void (*)(void))(*ctor++))();

  main();

  for (;;)
    ;
}

#pragma weak NMI_Handler                    = Default_Handler
#pragma weak HardFault_Handler              = Default_Handler
#pragma weak MemManage_Handler              = Default_Handler
#pragma weak BusFault_Handler               = Default_Handler
#pragma weak UsageFault_Handler             = Default_Handler
#pragma weak SVC_Handler                    = Default_Handler
#pragma weak DebugMon_Handler               = Default_Handler
#pragma weak PendSV_Handler                 = Default_Handler
#pragma weak SysTick_Handler                = Default_Handler
#pragma weak WWDG_IRQHandler                = Default_Handler
#pragma weak PVD_IRQHandler                 = Default_Handler
#pragma weak TAMP_STAMP_IRQHandler          = Default_Handler
#pragma weak RTC_WKUP_IRQHandler            = Default_Handler
#pragma weak FLASH_IRQHandler               = Default_Handler
#pragma weak RCC_IRQHandler                 = Default_Handler
#pragma weak EXTI0_IRQHandler               = Default_Handler
#pragma weak EXTI1_IRQHandler               = Default_Handler
#pragma weak EXTI2_IRQHandler               = Default_Handler
#pragma weak EXTI3_IRQHandler               = Default_Handler
#pragma weak EXTI4_IRQHandler               = Default_Handler
#pragma weak DMA1_Stream0_IRQHandler        = Default_Handler
#pragma weak DMA1_Stream1_IRQHandler        = Default_Handler
#pragma weak DMA1_Stream2_IRQHandler        = Default_Handler
#pragma weak DMA1_Stream3_IRQHandler        = Default_Handler
#pragma weak DMA1_Stream4_IRQHandler        = Default_Handler
#pragma weak DMA1_Stream5_IRQHandler        = Default_Handler
#pragma weak DMA1_Stream6_IRQHandler        = Default_Handler
#pragma weak ADC_IRQHandler                 = Default_Handler
#pragma weak CAN1_TX_IRQHandler             = Default_Handler
#pragma weak CAN1_RX0_IRQHandler            = Default_Handler
#pragma weak CAN1_RX1_IRQHandler            = Default_Handler
#pragma weak CAN1_SCE_IRQHandler            = Default_Handler
#pragma weak EXTI9_5_IRQHandler             = Default_Handler
#pragma weak TIM1_BRK_TIM9_IRQHandler       = Default_Handler
#pragma weak TIM1_UP_TIM10_IRQHandler       = Default_Handler
#pragma weak TIM1_TRG_COM_TIM11_IRQHandler  = Default_Handler
#pragma weak TIM1_CC_IRQHandler             = Default_Handler
#pragma weak TIM2_IRQHandler                = Default_Handler
#pragma weak TIM3_IRQHandler                = Default_Handler
#pragma weak TIM4_IRQHandler                = Default_Handler
#pragma weak I2C1_EV_IRQHandler             = Default_Handler
#pragma weak I2C1_ER_IRQHandler             = Default_Handler
#pragma weak I2C2_EV_IRQHandler             = Default_Handler
#pragma weak I2C2_ER_IRQHandler             = Default_Handler
#pragma weak SPI1_IRQHandler                = Default_Handler
#pragma weak SPI2_IRQHandler                = Default_Handler
#pragma weak USART1_IRQHandler              = Default_Handler
#pragma weak USART2_IRQHandler              = Default_Handler
#pragma weak USART3_IRQHandler              = Default_Handler
#pragma weak EXTI15_10_IRQHandler           = Default_Handler
#pragma weak RTC_Alarm_IRQHandler           = Default_Handler
#pragma weak OTG_FS_WKUP_IRQHandler         = Default_Handler
#pragma weak TIM8_BRK_TIM12_IRQHandler      = Default_Handler
#pragma weak TIM8_UP_TIM13_IRQHandler       = Default_Handler
#pragma weak TIM8_TRG_COM_TIM14_IRQHandler  = Default_Handler
#pragma weak TIM8_CC_IRQHandler             = Default_Handler
#pragma weak DMA1_Stream7_IRQHandler        = Default_Handler
#pragma weak FSMC_IRQHandler                = Default_Handler
#pragma weak SDIO_IRQHandler                = Default_Handler
#pragma weak TIM5_IRQHandler                = Default_Handler
#pragma weak SPI3_IRQHandler                = Default_Handler
#pragma weak UART4_IRQHandler               = Default_Handler
#pragma weak UART5_IRQHandler               = Default_Handler
#pragma weak TIM6_DAC_IRQHandler            = Default_Handler
#pragma weak TIM7_IRQHandler                = Default_Handler
#pragma weak DMA2_Stream0_IRQHandler        = Default_Handler
#pragma weak DMA2_Stream1_IRQHandler        = Default_Handler
#pragma weak DMA2_Stream2_IRQHandler        = Default_Handler
#pragma weak DMA2_Stream3_IRQHandler        = Default_Handler
#pragma weak DMA2_Stream4_IRQHandler        = Default_Handler
#pragma weak ETH_IRQHandler                 = Default_Handler
#pragma weak ETH_WKUP_IRQHandler            = Default_Handler
#pragma weak CAN2_TX_IRQHandler             = Default_Handler
#pragma weak CAN2_RX0_IRQHandler            = Default_Handler
#pragma weak CAN2_RX1_IRQHandler            = Default_Handler
#pragma weak CAN2_SCE_IRQHandler            = Default_Handler
#pragma weak OTG_FS_IRQHandler              = Default_Handler
#pragma weak DMA2_Stream5_IRQHandler        = Default_Handler
#pragma weak DMA2_Stream6_IRQHandler        = Default_Handler
#pragma weak DMA2_Stream7_IRQHandler        = Default_Handler
#pragma weak USART6_IRQHandler              = Default_Handler
#pragma weak I2C3_EV_IRQHandler             = Default_Handler
#pragma weak I2C3_ER_IRQHandler             = Default_Handler
#pragma weak OTG_HS_EP1_OUT_IRQHandler      = Default_Handler
#pragma weak OTG_HS_EP1_IN_IRQHandler       = Default_Handler
#pragma weak OTG_HS_WKUP_IRQHandler         = Default_Handler
#pragma weak OTG_HS_IRQHandler              = Default_Handler
#pragma weak DCMI_IRQHandler                = Default_Handler
#pragma weak CRYP_IRQHandler                = Default_Handler
#pragma weak HASH_RNG_IRQHandler            = Default_Handler
#pragma weak FPU_IRQHandler                 = Default_Handler

void Default_Handler(void)
{
  for (;;)
    ;
}
