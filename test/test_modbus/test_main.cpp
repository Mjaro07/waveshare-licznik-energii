#include <ModbusRtu.h>
#include <string.h>
#include <unity.h>

using namespace modbus;

void setUp() {}
void tearDown() {}

static size_t withCrc(uint8_t *f, size_t n) {
  uint16_t c = crc16(f, n);
  f[n] = c & 0xFF;
  f[n + 1] = c >> 8;
  return n + 2;
}

void test_request_known_vector() {
  // Przyklad z dokumentacji Modbus: 11 03 006B 0003 -> CRC 76 87
  uint8_t out[8];
  const uint8_t want[8] = {0x11, 0x03, 0x00, 0x6B, 0x00, 0x03, 0x76, 0x87};
  buildRead(out, 0x11, 3, 0x6B, 3);
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want, out, 8);
}

void test_response_ok_and_garbage_prefix() {
  uint8_t f[16] = {0x00, 0xFF, 0x01, 0x04, 0x04, 0x43, 0x66, 0x80, 0x00};
  size_t n = 2 + withCrc(f + 2, 7);
  uint16_t r[2];
  uint8_t exc = 0;
  TEST_ASSERT_TRUE(findResponse(f, n, 1, 4, 2, r, &exc) == Parse::Ok);
  TEST_ASSERT_EQUAL_DOUBLE(230.5, decode(RegType::F32, r));
  TEST_ASSERT_TRUE(findResponse(f, n - 1, 1, 4, 2, r, &exc) == Parse::Incomplete);
}

void test_response_rejects_bad() {
  uint8_t f[16] = {0x01, 0x04, 0x04, 0x43, 0x66, 0x80, 0x00};
  size_t n = withCrc(f, 7);
  uint16_t r[2];
  uint8_t exc = 0;
  TEST_ASSERT_TRUE(findResponse(f, n, 2, 4, 2, r, &exc) == Parse::Incomplete);  // inny adres
  f[4] ^= 1;
  TEST_ASSERT_TRUE(findResponse(f, n, 1, 4, 2, r, &exc) == Parse::Incomplete);  // zly CRC
}

void test_exception() {
  uint8_t f[8] = {0x01, 0x83, 0x02};
  size_t n = withCrc(f, 3);
  uint16_t r[2];
  uint8_t exc = 0;
  TEST_ASSERT_TRUE(findResponse(f, n, 1, 3, 2, r, &exc) == Parse::Exception);
  TEST_ASSERT_EQUAL_UINT8(2, exc);
}

void test_decode() {
  uint16_t a[2] = {0xFFFF, 0xFFFE};
  TEST_ASSERT_EQUAL_DOUBLE(65535, decode(RegType::U16, a));
  TEST_ASSERT_EQUAL_DOUBLE(-1, decode(RegType::I16, a));
  TEST_ASSERT_EQUAL_DOUBLE(-2, decode(RegType::I32, a));
  TEST_ASSERT_EQUAL_DOUBLE(4294967294.0, decode(RegType::U32, a));
  uint16_t s[2] = {0x0001, 0x0002};
  TEST_ASSERT_EQUAL_DOUBLE(65538, decode(RegType::U32, s));
  TEST_ASSERT_EQUAL_DOUBLE(131073, decode(RegType::U32S, s));
  uint16_t f[2] = {0x8000, 0x4366};
  TEST_ASSERT_EQUAL_DOUBLE(230.5, decode(RegType::F32S, f));
}

void test_type_names() {
  RegType t;
  for (uint8_t i = 0; i < 8; i++) {
    TEST_ASSERT_TRUE(typeFromName(typeName((RegType)i), &t));
    TEST_ASSERT_TRUE(t == (RegType)i);
  }
  TEST_ASSERT_FALSE(typeFromName("x", &t));
  TEST_ASSERT_FALSE(typeFromName(nullptr, &t));
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_request_known_vector);
  RUN_TEST(test_response_ok_and_garbage_prefix);
  RUN_TEST(test_response_rejects_bad);
  RUN_TEST(test_exception);
  RUN_TEST(test_decode);
  RUN_TEST(test_type_names);
  return UNITY_END();
}
