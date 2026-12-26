#include <winsock2.h>
#include <ws2tcpip.h>
#include <cstdint>
#include <fstream>
#include <iostream>

using namespace std;

int makePacket(char*, int, uint8_t, uint32_t, uint32_t, const char*, uint16_t);
bool readPacket(const char*, int, uint8_t&, uint32_t&, uint32_t&, char*, int, uint16_t&);
uint32_t updateChecksum(uint32_t, const char*, int, bool&);
uint16_t finishChecksum(uint32_t);
bool sendGoBackN(SOCKET, const sockaddr_in&, ifstream&, uint64_t, uint32_t, int&);
bool sendSelectiveRepeat(SOCKET, const sockaddr_in&, ifstream&, uint64_t, uint32_t, int&);

int waitForAck(SOCKET sock, const sockaddr_in& receiver, uint32_t id,
 ULONGLONG deadline, uint32_t& sequence) {
 while (GetTickCount64() < deadline) {
  ULONGLONG now = GetTickCount64();
  if (now >= deadline) break;
  long left = static_cast<long>(deadline - now);
  timeval wait{left / 1000, (left % 1000) * 1000};
  fd_set ready;
  FD_ZERO(&ready);
  FD_SET(sock, &ready);
  int result = select(0, &ready, nullptr, nullptr, &wait);
  if (result == SOCKET_ERROR) return -1;
  if (result == 0) break;

  char reply[1042], payload[1024];
  sockaddr_in peer{};
  int peerSize = sizeof(peer);
  int count = recvfrom(sock, reply, sizeof(reply), 0,
   reinterpret_cast<sockaddr*>(&peer), &peerSize);
  if (count == SOCKET_ERROR) {
   int error = WSAGetLastError();
   if (error == WSAEMSGSIZE || error == WSAECONNRESET || error == WSAETIMEDOUT) continue;
   return -1;
  }
  if (peer.sin_addr.s_addr != receiver.sin_addr.s_addr || peer.sin_port != receiver.sin_port) continue;

  uint8_t type = 0;
  uint32_t replyId = 0, replySequence = 0;
  uint16_t length = 0;
  if (!readPacket(reply, count, type, replyId, replySequence,
   payload, sizeof(payload), length)) continue;
  if (type == 2 && replyId == id && length == 0) {
   sequence = replySequence;
   return 1;
  }
 }

 return 0;
}

static bool sendAndWait(SOCKET sock, const sockaddr_in& receiver, uint8_t type,
 uint32_t id, uint32_t sequence, const char* data, uint16_t length, int& retries) {
 char packet[1042];
 int size = makePacket(packet, sizeof(packet), type, id, sequence, data, length);
 if (size == 0) return false;

 for (int attempt = 0; attempt < 6; attempt++) {
  if (attempt > 0) {
   retries++;
   cout << "Retry packet " << sequence << '\n';
  }

  int sent = sendto(sock, packet, size, 0,
   reinterpret_cast<const sockaddr*>(&receiver), sizeof(receiver));
  if (sent != size) {
   cerr << "Could not send packet: " << WSAGetLastError() << '\n';
   return false;
  }

  ULONGLONG deadline = GetTickCount64() + 500;
  while (true) {
   uint32_t ack = 0;
   int result = waitForAck(sock, receiver, id, deadline, ack);
   if (result < 0) return false;
   if (result == 0) break;
   if (ack == sequence) return true;
  }
 }

 cerr << "No ACK for packet " << sequence << '\n';
 return false;
}

bool sendFile(SOCKET sock, const sockaddr_in& receiver, const char* path, int mode) {
 if (mode < 0 || mode > 2) return false;
 ifstream file(path, ios::binary);
 if (!file) {
  cerr << "Could not open the input file\n";
  return false;
 }

 char data[1024];
 uint64_t fileSize = 0;
 uint32_t sum = 0;
 bool odd = false;
 while (true) {
  file.read(data, sizeof(data));
  int count = static_cast<int>(file.gcount());
  if (file.bad() || (file.fail() && !file.eof())) {
   cerr << "Could not read the input file\n";
   return false;
  }
  fileSize += count;
  if (fileSize > 1073741824ull) {
   cerr << "Maximum file size is 1 GB\n";
   return false;
  }
  sum = updateChecksum(sum, data, count, odd);
  if (file.eof()) break;
 }

 file.clear();
 file.seekg(0);
 if (!file) return false;

 char metadata[11];
 uint16_t metadataLength = mode == 0 ? 10 : 11;
 for (int i = 0; i < 8; i++) metadata[i] = static_cast<char>((fileSize >> (56 - 8 * i)) & 0xffu);
 uint16_t checksum = finishChecksum(sum);
 metadata[8] = static_cast<char>(checksum >> 8);
 metadata[9] = static_cast<char>(checksum & 0xffu);
 metadata[10] = static_cast<char>(mode);

 uint32_t id = GetCurrentProcessId();
 uint32_t sequence = 0;
 int retries = 0;
 ULONGLONG start = GetTickCount64();
 if (!sendAndWait(sock, receiver, 3, id, sequence, metadata, metadataLength, retries)) return false;

 uint64_t sentBytes = 0;
 sequence = 1;
 if (mode != 0) {
  bool sent = false;
  if (mode == 1) sent = sendGoBackN(sock, receiver, file, fileSize, id, retries);
  else sent = sendSelectiveRepeat(sock, receiver, file, fileSize, id, retries);
  if (!sent) return false;

  file.read(data, 1);
  if (file.gcount() != 0 || file.bad() || !file.eof()) {
   cerr << "Input file changed during transfer\n";
   return false;
  }
  sentBytes = fileSize;
  sequence = static_cast<uint32_t>((fileSize + 1023) / 1024) + 1;
 }
 while (mode == 0) {
  file.read(data, sizeof(data));
  int count = static_cast<int>(file.gcount());
  if (file.bad() || (file.fail() && !file.eof())) {
   cerr << "Could not read the input file\n";
   return false;
  }

  if (count > 0) {
   if (sentBytes + count > fileSize) {
    cerr << "Input file changed during transfer\n";
    return false;
   }
   if (!sendAndWait(sock, receiver, 1, id, sequence, data, static_cast<uint16_t>(count), retries)) return false;
   sentBytes += count;
   sequence++;
  }
  if (file.eof()) break;
 }

 if (sentBytes != fileSize) {
  cerr << "Input file changed during transfer\n";
  return false;
 }
 if (!sendAndWait(sock, receiver, 4, id, sequence, nullptr, 0, retries)) return false;

 cout << "File sent: " << sentBytes << " bytes\n";
 if (mode == 1) cout << "Mode: Go-Back-N, window: 4\n";
 if (mode == 2) cout << "Mode: Selective Repeat, window: 4\n";
 cout << "Retransmissions: " << retries << '\n';
 cout << "Time: " << GetTickCount64() - start << " ms\n";
 return true;
}
