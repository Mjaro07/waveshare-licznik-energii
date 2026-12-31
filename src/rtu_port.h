#pragma once
#include <driver/uart.h>

#include "config.h"

// Wynik odczytu: 0 = OK, 1..127 = kod wyjatku Modbus, ponizej zera = blad transmisji
constexpr int RTU_OK = 0;
constexpr int RTU_TIMEOUT = -1;  // cisza na magistrali
constexpr int RTU_BAD = -2;      // cos przyszlo, ale nie jest poprawna ramka

// Port RS485 jako Modbus RTU master. Kierunkiem (EN) steruje sprzetowo UART.
class RtuPort {
 public:
  bool begin(uart_port_t uart, int tx, int rx, int en);
  void apply(const PortCfg &cfg);
  int read(uint8_t addr, uint8_t fc, uint16_t reg, uint16_t count, uint16_t *regs);

 private:
  uart_port_t uart_ = UART_NUM_1;
  PortCfg cfg_;
};
