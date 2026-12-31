#include "ModbusRtu.h"

#include <string.h>

namespace modbus {

uint16_t crc16(const uint8_t *data, size_t len) {
  uint16_t crc = 0xFFFF;
  for (size_t i = 0; i < len; i++) {
    crc ^= data[i];
    for (int b = 0; b < 8; b++) crc = (crc & 1) ? (crc >> 1) ^ 0xA001 : crc >> 1;
  }
  return crc;
}

void buildRead(uint8_t *out, uint8_t addr, uint8_t fc, uint16_t reg, uint16_t count) {
  out[0] = addr;
  out[1] = fc;
  out[2] = reg >> 8;
  out[3] = reg & 0xFF;
  out[4] = count >> 8;
  out[5] = count & 0xFF;
  uint16_t crc = crc16(out, 6);
  out[6] = crc & 0xFF;
  out[7] = crc >> 8;
}

static bool crcOk(const uint8_t *p, size_t len) {
  uint16_t crc = crc16(p, len - 2);
  return p[len - 2] == (crc & 0xFF) && p[len - 1] == (crc >> 8);
}

Parse findResponse(const uint8_t *buf, size_t len, uint8_t addr, uint8_t fc, uint16_t count,
                   uint16_t *regs, uint8_t *exc) {
  const size_t full = 5 + 2 * (size_t)count;
  for (size_t o = 0; o + 5 <= len; o++) {
    const uint8_t *p = buf + o;
    if (p[0] != addr) continue;
    if (p[1] == (fc | 0x80) && crcOk(p, 5)) {
      *exc = p[2];
      return Parse::Exception;
    }
    if (p[1] == fc && p[2] == 2 * count && len - o >= full && crcOk(p, full)) {
      for (uint16_t i = 0; i < count; i++) regs[i] = (uint16_t)(p[3 + 2 * i] << 8) | p[4 + 2 * i];
      return Parse::Ok;
    }
  }
  return Parse::Incomplete;
}

uint8_t regCount(RegType t) { return (t == RegType::U16 || t == RegType::I16) ? 1 : 2; }

double decode(RegType t, const uint16_t *r) {
  if (t == RegType::U16) return r[0];
  if (t == RegType::I16) return (int16_t)r[0];
  const bool swapped = t == RegType::U32S || t == RegType::I32S || t == RegType::F32S;
  const uint32_t v = swapped ? ((uint32_t)r[1] << 16) | r[0] : ((uint32_t)r[0] << 16) | r[1];
  if (t == RegType::U32 || t == RegType::U32S) return v;
  if (t == RegType::I32 || t == RegType::I32S) return (int32_t)v;
  float f;
  memcpy(&f, &v, sizeof f);
  return f;
}

static const char *const NAMES[] = {"u16", "i16", "u32", "i32", "f32", "u32s", "i32s", "f32s"};

const char *typeName(RegType t) { return NAMES[(uint8_t)t]; }

bool typeFromName(const char *s, RegType *out) {
  if (!s) return false;
  for (uint8_t i = 0; i < sizeof NAMES / sizeof *NAMES; i++) {
    if (!strcmp(s, NAMES[i])) {
      *out = (RegType)i;
      return true;
    }
  }
  return false;
}

}  // namespace modbus
