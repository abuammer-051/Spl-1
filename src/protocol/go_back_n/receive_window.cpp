#include <cstdint>

using namespace std;

int receiveGoBackN(uint32_t sequence, uint32_t expected,
 const char* data, uint16_t length, char buffer[4][1024],
 uint16_t lengths[4], uint32_t& ack) {
 ack = expected - 1;
 if (sequence != expected) return 0;

 int slot = expected % 4;
 for (int i = 0; i < length; i++) buffer[slot][i] = data[i];
 lengths[slot] = length;
 ack = sequence;
 return 1;
}
