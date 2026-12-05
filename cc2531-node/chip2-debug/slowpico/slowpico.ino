// Pico CC Debugger — bit-bang giao thức TI CC Debugger, nhận lệnh qua USB CDC.
// Dùng với cc_flash.py. Chân: RESET=GP2, DC=GP3, DD=GP4, GND=GND.
// Gốc giao thức: n3rd4n1/ccdbg (MIT) — giữ nguyên ccdbg.c/.h, chỉ đổi lớp GPIO.

#include <Arduino.h>

extern "C" {
#include "ccdbg.h"
extern int ccdbg_noUnlock;
}

#define PIN_RESET 10
#define PIN_DC    11
#define PIN_DD    12

extern "C" {

int ccdbgDevice_initialize(void) {
  pinMode(PIN_RESET, OUTPUT);
  pinMode(PIN_DC, OUTPUT);
  pinMode(PIN_DD, INPUT);
  digitalWrite(PIN_RESET, HIGH);
  digitalWrite(PIN_DC, LOW);
  return 0;
}

void ccdbgDevice_destroy(void) {
  pinMode(PIN_RESET, INPUT);
  pinMode(PIN_DC, INPUT);
  pinMode(PIN_DD, INPUT);
}

void ccdbgDevice_setPinState(CCDBG_PIN pin, int high) {
  int p = (pin == CCDBG_PIN_RESET) ? PIN_RESET : (pin == CCDBG_PIN_DC ? PIN_DC : PIN_DD);
  digitalWrite(p, high ? HIGH : LOW);
}

int ccdbgDevice_getPinState(CCDBG_PIN pin) {
  return digitalRead(pin == CCDBG_PIN_DD ? PIN_DD : PIN_DC);
}

void ccdbgDevice_setPinDirection(CCDBG_PIN pin, int output) {
  int p = (pin == CCDBG_PIN_RESET) ? PIN_RESET : (pin == CCDBG_PIN_DC ? PIN_DC : PIN_DD);
  pinMode(p, output ? OUTPUT : INPUT);
}

/* Độ dài mỗi nửa xung debug clock, tính bằng microsecond. Chip revision cũ
 * hoặc dây dài có thể cần chậm hơn; đổi bằng lệnh N (xem handle()). */
int ccdbg_delayUs = 1;

void ccdbgDevice_delay(void) {
  delayMicroseconds(ccdbg_delayUs);
}

}  // extern "C"

static CCDBG_INFO chip;
static bool identified = false;

static int hexNibble(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static bool parseHexBytes(const String &s, unsigned char *out, size_t maxLen, size_t *got) {
  if (s.length() % 2) return false;
  size_t n = s.length() / 2;
  if (n > maxLen) return false;
  for (size_t i = 0; i < n; i++) {
    int hi = hexNibble(s[2 * i]), lo = hexNibble(s[2 * i + 1]);
    if (hi < 0 || lo < 0) return false;
    out[i] = (unsigned char)((hi << 4) | lo);
  }
  *got = n;
  return true;
}

static unsigned long parseHexUL(const String &s) {
  unsigned long v = 0;
  for (unsigned int i = 0; i < s.length(); i++) {
    int n = hexNibble(s[i]);
    if (n < 0) return 0;
    v = (v << 4) | (unsigned long)n;
  }
  return v;
}

static void hexToBytes(const String &s, unsigned char *out, size_t cap, size_t *nout) {
  size_t n = 0;
  for (unsigned int i = 0; i + 1 < s.length() && n < cap; i += 2) {
    int hi = hexNibble(s[i]), lo = hexNibble(s[i + 1]);
    if (hi < 0 || lo < 0) break;
    out[n++] = (unsigned char)((hi << 4) | lo);
  }
  *nout = n;
}

static void printHex(const unsigned char *d, size_t n) {
  static const char *H = "0123456789ABCDEF";
  for (size_t i = 0; i < n; i++) {
    Serial.write(H[d[i] >> 4]);
    Serial.write(H[d[i] & 15]);
  }
}

static void handle(String line) {
  line.trim();
  if (!line.length()) return;
  String cmd = line.substring(0, line.indexOf(' '));

  if (cmd == "P") {
    Serial.println("PONG PICO_CCDBG 1");
    return;
  }

  if (cmd == "I") {
    identified = false;
    memset(&chip, 0, sizeof(chip));
    CCDBG_ID id = ccdbg_identifyChip(&chip);
    if (id == CCDBG_INVALID_ID) { Serial.println("ERR identify"); return; }
    identified = true;
    Serial.print("ID ");
    if (chip.id < 16) Serial.print('0');
    Serial.print(chip.id, HEX);
    Serial.print(" REV ");
    if (chip.rev < 16) Serial.print('0');
    Serial.print(chip.rev, HEX);
    Serial.print(" FLASH_KB ");
    Serial.print(chip.flashSize / 1024);
    Serial.print(" IEEE ");
    printHex(chip.ieeeAddress, chip.ieeeAddressLength);
    Serial.print(" LOCKED ");
    Serial.println(chip.isLocked ? 1 : 0);
    return;
  }

  if (cmd == "PINS") {
    // PINS — in ra chính xác GPIO mà firmware đang điều khiển.
    Serial.print("PINS RESET=GP");
    Serial.print(PIN_RESET);
    Serial.print(" DC=GP");
    Serial.print(PIN_DC);
    Serial.print(" DD=GP");
    Serial.print(PIN_DD);
    Serial.print(" DELAY_US=");
    Serial.println(ccdbg_delayUs);
    return;
  }

  if (cmd == "DRIVE") {
    // DRIVE <rst> <dc> — giữ mức 2 chân ra để đo bằng đồng hồ vạn năng.
    // DRIVE 0 0 -> RESET=0V, DC=0V;  DRIVE 1 1 -> cả hai 3.3V.
    int sp = line.indexOf(' ');
    int rst = line.substring(sp + 1, line.indexOf(' ', sp + 1)).toInt();
    int dc = line.substring(line.indexOf(' ', sp + 1) + 1).toInt();
    pinMode(PIN_RESET, OUTPUT);
    pinMode(PIN_DC, OUTPUT);
    digitalWrite(PIN_RESET, rst ? HIGH : LOW);
    digitalWrite(PIN_DC, dc ? HIGH : LOW);
    Serial.print("DRIVE RESET=");
    Serial.print(rst);
    Serial.print(" DC=");
    Serial.println(dc);
    return;
  }

  if (cmd == "SENSE") {
    // SENSE — đọc mức hiện tại của DD và DC (không kéo chân nào).
    pinMode(PIN_DD, INPUT);
    Serial.print("SENSE DD=");
    Serial.print(digitalRead(PIN_DD));
    Serial.print(" DC=");
    Serial.println(digitalRead(PIN_DC));
    return;
  }

  if (cmd == "N") {
    // N <us> — độ dài nửa xung debug clock, THẬP PHÂN, 1..2000 us.
    long us = line.substring(line.indexOf(' ') + 1).toInt();
    if (us < 1 || us > 2000) { Serial.println("ERR us"); return; }
    ccdbg_delayUs = (int)us;
    Serial.print("DELAY ");
    Serial.println(ccdbg_delayUs);
    return;
  }

  if (cmd == "RST") {
    // RST — vào debug mode bằng tay, timing chậm theo SWRA124:
    // giữ RESET=0 >=10 ms, 2 xung DC (nửa xung 10 us) trong lúc RESET=0,
    // thả RESET=1, chờ 2 ms. Sau đó phải gửi I.
    pinMode(PIN_RESET, OUTPUT);
    pinMode(PIN_DC, OUTPUT);
    pinMode(PIN_DD, INPUT);
    digitalWrite(PIN_DC, LOW);
    digitalWrite(PIN_RESET, LOW);
    delay(15);
    for (int i = 0; i < 2; i++) {
      digitalWrite(PIN_DC, HIGH); delayMicroseconds(10);
      digitalWrite(PIN_DC, LOW);  delayMicroseconds(10);
    }
    digitalWrite(PIN_RESET, HIGH);
    delay(2);
    Serial.println("OK reset-entry");
    return;
  }

  if (cmd == "RST2") {
    // RST2 <holdMs> <halfUs> <pulses> — entry rất chậm cho board có tụ/trở trên DC.
    int a = line.indexOf(' ');
    int b = line.indexOf(' ', a + 1);
    int c = line.indexOf(' ', b + 1);
    long holdMs = line.substring(a + 1, b).toInt();
    long halfUs = line.substring(b + 1, c).toInt();
    int pulses   = line.substring(c + 1).toInt();
    if (holdMs < 0 || holdMs > 2000 || halfUs < 1 || halfUs > 5000 || pulses < 1 || pulses > 20) {
      Serial.println("ERR args"); return;
    }
    pinMode(PIN_RESET, OUTPUT);
    pinMode(PIN_DC, OUTPUT);
    pinMode(PIN_DD, INPUT);
    digitalWrite(PIN_DC, LOW);
    digitalWrite(PIN_RESET, LOW);
    delay(holdMs);
    for (int i = 0; i < pulses; i++) {
      digitalWrite(PIN_DC, HIGH); delayMicroseconds(halfUs);
      digitalWrite(PIN_DC, LOW);  delayMicroseconds(halfUs);
    }
    digitalWrite(PIN_RESET, HIGH);
    delay(5);
    Serial.print("OK entry hold=");
    Serial.print(holdMs);
    Serial.print("ms half=");
    Serial.print(halfUs);
    Serial.print("us pulses=");
    Serial.println(pulses);
    return;
  }

  if (cmd == "RAWID") {
    // RAWID — gửi thẳng GET_CHIP_ID (0x68) và in ra những gì nhận được.
    unsigned short out = 0;
    int r = ccdbg_command(CCDBG_COMMAND_GET_CHIP_ID, 0, 0, 0, &out, 2);
    if (r < 0) { Serial.println("RAWID none"); return; }
    Serial.print("RAWID ");
    Serial.print((out >> 8) & 0xff, HEX);
    Serial.print(' ');
    Serial.println(out & 0xff, HEX);
    return;
  }

  if (cmd == "RAWSTAT") {
    // RAWSTAT — READ_STATUS (0x34), cho biết chip có nghe lệnh không.
    int v = ccdbg_command(CCDBG_COMMAND_READ_STATUS, 0, 0, 0, 0, 2);
    if (v < 0) { Serial.println("RAWSTAT none"); return; }
    Serial.print("RAWSTAT ");
    Serial.println(v & 0xff, HEX);
    return;
  }

  if (cmd == "G") {
    // G — doc trang thai chan debug de biet day co noi that khong.
    // DD float (khong noi) se doc 1 mai; mot chip dang chay se keo DD.
    pinMode(PIN_DD, INPUT);
    pinMode(PIN_DC, OUTPUT);
    digitalWrite(PIN_DC, LOW);
    delayMicroseconds(5);
    int dd_low = digitalRead(PIN_DD);
    digitalWrite(PIN_DC, HIGH);
    delayMicroseconds(5);
    int dd_high = digitalRead(PIN_DD);
    digitalWrite(PIN_RESET, HIGH);
    delayMicroseconds(5);
    int dd_reset_high = digitalRead(PIN_DD);
    digitalWrite(PIN_RESET, LOW);
    delayMicroseconds(5);
    int dd_reset_low = digitalRead(PIN_DD);
    digitalWrite(PIN_RESET, HIGH);
    Serial.print("PINS DD(dc0)=");
    Serial.print(dd_low);
    Serial.print(" DD(dc1)=");
    Serial.print(dd_high);
    Serial.print(" DD(rst1)=");
    Serial.print(dd_reset_high);
    Serial.print(" DD(rst0)=");
    Serial.print(dd_reset_low);
    Serial.print(" DELAY_US=");
    Serial.println(ccdbg_delayUs);
    return;
  }

  if (!identified) { Serial.println("ERR not identified; send I first"); return; }

  if (cmd == "Y") {
    // Y <addr> <hex> — ghi XDATA (vd 178D 68656C6C6F).
    int sp = line.indexOf(' ');
    int sp2 = line.indexOf(' ', sp + 1);
    unsigned long addr = parseHexUL(line.substring(sp + 1, sp2));
    String h = line.substring(sp2 + 1);
    h.trim();
    unsigned char buf[64];
    size_t n = 0;
    hexToBytes(h, buf, sizeof(buf), &n);
    int r = ccdbg_writeMemory(&chip, addr, (unsigned int)n, buf, 1);
    Serial.println(r == 0 ? "OK" : "ERR write");
    return;
  }

  if (cmd == "X") {
    // X <addr> — doc thanh ghi XDATA tho (vd 6276 = CHIPINFO0, 624A = CHIPID)
    unsigned long addr = parseHexUL(line.substring(line.indexOf(' ') + 1));
    int v = ccdbg_readMemory(&chip, addr, 0, 0);
    if (v < 0) { Serial.println("ERR mem"); return; }
    Serial.print("MEM ");
    Serial.print(addr, HEX);
    Serial.print(' ');
    Serial.println((unsigned long)v, HEX);
    return;
  }

  if (cmd == "Z") {
    // Z <KB> — ep dung luong flash (de thu xem chip that 128K hay 256K)
    unsigned long kb = parseHexUL(line.substring(line.indexOf(' ') + 1));
    if (kb < 32 || kb > 256) { Serial.println("ERR kb"); return; }
    chip.flashSize = kb * 1024UL;
    chip.writableFlashSize = chip.flashSize - 16;
    chip.numberOfFlashPages = chip.flashSize / 2048UL;
    ccdbg_noUnlock = 1;
    Serial.print("FLASH_SET ");
    Serial.print(kb);
    Serial.print(" KB, writable 0x");
    Serial.println(chip.writableFlashSize, HEX);
    return;
  }

  if (cmd == "E") {
    int r = ccdbg_eraseFlash(&chip);
    Serial.println(r == 0 ? "OK" : "ERR erase");
    return;
  }

  if (cmd == "S") {
    unsigned short st = 0;
    int r = ccdbg_command(CCDBG_COMMAND_RESUME, 0, 0, 0, &st, 3);
    Serial.println(r < 0 ? "ERR resume" : "OK");
    return;
  }

  if (cmd == "H") {
    // H — halt the core WITHOUT reset, so live RF registers can be read
    unsigned short st = 0;
    int r = ccdbg_command(CCDBG_COMMAND_HALT, 0, 0, 0, &st, 3);
    Serial.println(r < 0 ? "ERR halt" : "OK");
    return;
  }

  if (cmd == "C") {
    // C — doc debug config register (bit 2 = DMA_PAUSED)
    unsigned short st = 0;
    if (ccdbg_command(CCDBG_COMMAND_RD_CONFIG, 0, 0, 0, &st, 3) < 0) {
      Serial.println("ERR rdconfig");
      return;
    }
    Serial.print("CONFIG ");
    Serial.println((unsigned long)(st & 0xff), HEX);
    return;
  }

  if (cmd == "D") {
    // D — clear DMA_PAUSED so AES DMA can run while the target is debugged
    unsigned short st = 0;
    unsigned char v;
    if (ccdbg_command(CCDBG_COMMAND_RD_CONFIG, 0, 0, 0, &st, 3) < 0) {
      Serial.println("ERR rdconfig");
      return;
    }
    v = (unsigned char)(st & 0xff);
    v &= (unsigned char)~CCDBG_CONFIG_DMA_PAUSED;
    if (ccdbg_command(CCDBG_COMMAND_WR_CONFIG, 1, &v, 0, 0, 3) < 0) {
      Serial.println("ERR wrconfig");
      return;
    }
    Serial.println("OK");
    return;
  }

  if (cmd == "R") {
    int sp = line.indexOf(' ');
    int sp2 = line.indexOf(' ', sp + 1);
    unsigned long addr = parseHexUL(line.substring(sp + 1, sp2));
    unsigned long len = parseHexUL(line.substring(sp2 + 1));
    if (len == 0 || len > 2048) { Serial.println("ERR len"); return; }
    static unsigned char buf[2048];
    int n = ccdbg_readFlash(&chip, addr, len, buf);
    if (n < 0) { Serial.println("ERR read"); return; }
    Serial.print("OK ");
    printHex(buf, (size_t)n);
    Serial.println();
    return;
  }

  if (cmd == "W" || cmd == "V") {
    int sp = line.indexOf(' ');
    int sp2 = line.indexOf(' ', sp + 1);
    int sp3 = line.indexOf(' ', sp2 + 1);
    unsigned long addr = parseHexUL(line.substring(sp + 1, sp2));
    unsigned long len = parseHexUL(line.substring(sp2 + 1, sp3));
    static unsigned char buf[2048];
    size_t got = 0;
    if (!parseHexBytes(line.substring(sp3 + 1), buf, sizeof(buf), &got) || got != len) {
      Serial.println("ERR hex");
      return;
    }
    if (cmd == "W") {
      int n = ccdbg_writeFlash(&chip, addr, len, buf, 0);
      Serial.println((unsigned int)n == len ? "OK" : "ERR write");
    } else {
      static unsigned char rb[2048];
      int n = ccdbg_readFlash(&chip, addr, len, rb);
      bool same = (unsigned int)n == len && memcmp(rb, buf, len) == 0;
      Serial.println(same ? "OK" : "ERR mismatch");
    }
    return;
  }

  Serial.println("ERR unknown command");
}

static String inLine;

void setup() {
  Serial.begin(115200);
  unsigned long t0 = millis();
  while (!Serial && millis() - t0 < 3000) delay(10);
  ccdbgDevice_initialize();
  ccdbg_retries=100;
  inLine.reserve(5000);
  Serial.println("READY PICO_CCDBG");
}

void loop() {
  int n = Serial.available();
  if (n > 0) {
    char tmp[256];
    if (n > (int)sizeof(tmp)) n = sizeof(tmp);
    Serial.readBytes(tmp, n);
    for (int i = 0; i < n; i++) {
      char c = tmp[i];
      if (c == '\n' || c == '\r') {
        if (inLine.length()) { handle(inLine); inLine = ""; }
      } else if (inLine.length() < 5000) {
        inLine += c;
      }
    }
  }
}
