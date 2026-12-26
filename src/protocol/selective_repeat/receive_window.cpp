#include <cstdint>

using namespace std;

int receiveSelectiveRepeat(uint32_t sequence, uint32_t expected,
 const char* data, uint16_t length, char buffer[4][1024],
 uint16_t lengths[4], uint32_t& ack) {
 if (sequence >= expected + 4) return -1;

 ack = sequence;
 if (sequence < expected) return 0;

 int slot = sequence % 4;
 if (lengths[slot] == 0) {
  for (int i = 0; i < length; i++) buffer[slot][i] = data[i];
  lengths[slot] = length;
 }

 int ready = 0;
 while (ready < 4 && lengths[(expected + ready) % 4] != 0) ready++;
 return ready;
}
