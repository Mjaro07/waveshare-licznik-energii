// Czysta logika Modbus RTU (bez sprzetu), testowalna na komputerze.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace modbus {

enum class RegType : uint8_t { U16, I16, U32, I32, F32, U32S, I32S, F32S };  // S = zamienione slowa (CDAB)

uint16_t crc16(const uint8_t *data, size_t len);

// Zapytanie o `count` rejestrow; out musi miec 8 bajtow.
void buildRead(uint8_t *out, uint8_t addr, uint8_t fc, uint16_t reg, uint16_t count);

enum class Parse : uint8_t { Incomplete, Ok, Exception };

// Szuka poprawnej odpowiedzi w buforze, pomijajac ewentualne smieci na poczatku.
// Ok: regs[count] wypelnione. Exception: *exc = kod bledu zwrocony przez licznik.
Parse findResponse(const uint8_t *buf, size_t len, uint8_t addr, uint8_t fc, uint16_t count,
                   uint16_t *regs, uint8_t *exc);

uint8_t regCount(RegType t);
double decode(RegType t, const uint16_t *regs);
const char *typeName(RegType t);
bool typeFromName(const char *s, RegType *out);

}  // namespace modbus
