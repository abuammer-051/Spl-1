#include <winsock2.h>
#include <ws2tcpip.h>
#include <cstdint>
#include <fstream>
#include <iostream>

using namespace std;

int makePacket(char*, int, uint8_t, uint32_t, uint32_t, const char*, uint16_t);
int waitForAck(SOCKET, const sockaddr_in&, uint32_t, ULONGLONG, uint32_t&);

bool sendSelectiveRepeat(SOCKET sock, const sockaddr_in& receiver, ifstream& file,
 uint64_t fileSize, uint32_t id, int& retries) {
 const int windowSize = 4;
 char packets[windowSize][1042];
 int sizes[windowSize]{};
 int attempts[windowSize]{};
 bool acknowledged[windowSize]{};
 ULONGLONG sentAt[windowSize]{};
 uint32_t total = static_cast<uint32_t>((fileSize + 1023) / 1024);
 uint32_t base = 1, next = 1;

 while (base <= total) {
  while (next <= total && next < base + windowSize) {
   int slot = next % windowSize;
   uint64_t remaining = fileSize - static_cast<uint64_t>(next - 1) * 1024;
   uint16_t length = static_cast<uint16_t>(remaining > 1024 ? 1024 : remaining);
   char data[1024];
   file.read(data, length);
   if (!file || file.gcount() != length) {
    cerr << "Could not read the expected file data\n";
    return false;
   }

   sizes[slot] = makePacket(packets[slot], sizeof(packets[slot]), 1,
    id, next, data, length);
   if (sizes[slot] == 0) return false;
   int sent = sendto(sock, packets[slot], sizes[slot], 0,
    reinterpret_cast<const sockaddr*>(&receiver), sizeof(receiver));
   if (sent != sizes[slot]) {
    cerr << "Could not send packet " << next << '\n';
    return false;
   }
   attempts[slot] = 1;
   acknowledged[slot] = false;
   sentAt[slot] = GetTickCount64();
   next++;
  }

  ULONGLONG deadline = GetTickCount64() + 500;
  for (uint32_t sequence = base; sequence < next; sequence++) {
   int slot = sequence % windowSize;
   if (!acknowledged[slot] && sentAt[slot] + 500 < deadline) {
    deadline = sentAt[slot] + 500;
   }
  }

  uint32_t ack = 0;
  int result = waitForAck(sock, receiver, id, deadline, ack);
  if (result < 0) return false;
  if (result > 0) {
   if (ack >= base && ack < next) {
    acknowledged[ack % windowSize] = true;
    while (base < next && acknowledged[base % windowSize]) base++;
   }
   continue;
  }

  ULONGLONG now = GetTickCount64();
  for (uint32_t sequence = base; sequence < next; sequence++) {
   int slot = sequence % windowSize;
   if (acknowledged[slot] || now < sentAt[slot] + 500) continue;
   if (attempts[slot] >= 6) {
    cerr << "No ACK for packet " << sequence << '\n';
    return false;
   }
   int sent = sendto(sock, packets[slot], sizes[slot], 0,
    reinterpret_cast<const sockaddr*>(&receiver), sizeof(receiver));
   if (sent != sizes[slot]) {
    cerr << "Could not resend packet " << sequence << '\n';
    return false;
   }
   sentAt[slot] = GetTickCount64();
   attempts[slot]++;
   retries++;
   cout << "Retry packet " << sequence << '\n';
  }
 }

 return true;
}
