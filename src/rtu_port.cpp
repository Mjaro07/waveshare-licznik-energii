#include "rtu_port.h"

bool RtuPort::begin(uart_port_t uart, int tx, int rx, int en) {
  uart_ = uart;
  uart_config_t c = {};
  c.baud_rate = 9600;
  c.data_bits = UART_DATA_8_BITS;
  c.parity = UART_PARITY_DISABLE;
  c.stop_bits = UART_STOP_BITS_1;
  c.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
  c.source_clk = UART_SCLK_APB;
  bool ok = uart_param_config(uart_, &c) == ESP_OK &&
            uart_set_pin(uart_, tx, rx, en, UART_PIN_NO_CHANGE) == ESP_OK &&
            uart_driver_install(uart_, 512, 0, 0, nullptr, 0) == ESP_OK &&
            uart_set_mode(uart_, UART_MODE_RS485_HALF_DUPLEX) == ESP_OK;
  if (ok) {
    uart_set_rx_full_threshold(uart_, 1);
    uart_set_rx_timeout(uart_, 2);
  }
  return ok;
}

void RtuPort::apply(const PortCfg &cfg) {
  cfg_ = cfg;
  uart_set_baudrate(uart_, cfg.baud);
  uart_set_parity(uart_, cfg.parity == 'E'   ? UART_PARITY_EVEN
                         : cfg.parity == 'O' ? UART_PARITY_ODD
                                             : UART_PARITY_DISABLE);
  uart_set_stop_bits(uart_, cfg.stop == 2 ? UART_STOP_BITS_2 : UART_STOP_BITS_1);
}

int RtuPort::read(uint8_t addr, uint8_t fc, uint16_t reg, uint16_t count, uint16_t *regs) {
  uint8_t tx[8], rx[64];
  if (5 + 2 * count > (int)sizeof rx) return RTU_BAD;
  modbus::buildRead(tx, addr, fc, reg, count);

  // Cisza miedzy ramkami: 3,5 znaku, ale nie mniej niz 5 ms (wolniejsze liczniki)
  const uint32_t gapMs = 38500 / cfg_.baud + 1;
  vTaskDelay(pdMS_TO_TICKS(gapMs < 5 ? 5 : gapMs));

  uart_flush_input(uart_);
  uart_write_bytes(uart_, (const char *)tx, sizeof tx);
  uart_wait_tx_done(uart_, pdMS_TO_TICKS(200));

  const uint32_t frameMs = (5 + 2 * count) * 12000UL / cfg_.baud + 5;
  const uint32_t limit = cfg_.timeoutMs + frameMs;
  const uint32_t start = millis();
  size_t len = 0;
  while (millis() - start < limit && len < sizeof rx) {
    if (uart_read_bytes(uart_, rx + len, 1, pdMS_TO_TICKS(5)) != 1) continue;
    len++;
    uint8_t exc = 0;
    switch (modbus::findResponse(rx, len, addr, fc, count, regs, &exc)) {
      case modbus::Parse::Ok: return RTU_OK;
      case modbus::Parse::Exception: return exc ? exc : RTU_BAD;
      default: break;
    }
  }
  return len ? RTU_BAD : RTU_TIMEOUT;
}
