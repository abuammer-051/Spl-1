#include <windows.h>
#include <bcrypt.h>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <string>

using namespace std;

static bool openKey(const char* path, BCRYPT_ALG_HANDLE& algorithm, BCRYPT_KEY_HANDLE& key) {
 unsigned char bytes[33]{};
 ifstream file(path, ios::binary);
 file.read(reinterpret_cast<char*>(bytes), sizeof(bytes));
 bool valid = file.gcount() == 32 && file.eof() && !file.bad();
 file.close();
 if (!valid) {
  SecureZeroMemory(bytes, sizeof(bytes));
  cerr << "The key file must contain exactly 32 bytes\n";
  return false;
 }

 NTSTATUS status = BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_AES_ALGORITHM, nullptr, 0);
 if (status >= 0) {
  status = BCryptSetProperty(algorithm, BCRYPT_CHAINING_MODE,
   reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_GCM)),
   sizeof(BCRYPT_CHAIN_MODE_GCM), 0);
 }
 if (status >= 0) {
  status = BCryptGenerateSymmetricKey(algorithm, &key, nullptr, 0, bytes, 32, 0);
 }
 SecureZeroMemory(bytes, sizeof(bytes));
 if (status < 0) {
  if (algorithm != nullptr) BCryptCloseAlgorithmProvider(algorithm, 0);
  algorithm = nullptr;
  cerr << "Could not prepare AES-256-GCM\n";
  return false;
 }
 return true;
}

static bool decryptData(HANDLE input, HANDLE output, BCRYPT_KEY_HANDLE key,
 unsigned char header[32], unsigned char tag[16], uint64_t size) {
 unsigned char encrypted[65536], data[65536];
 unsigned char mac[16]{}, iv[16]{};
 BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO auth;
 BCRYPT_INIT_AUTH_MODE_INFO(auth);
 auth.pbNonce = header + 16;
 auth.cbNonce = 12;
 auth.pbAuthData = header;
 auth.cbAuthData = 32;
 auth.pbTag = tag;
 auth.cbTag = 16;
 auth.pbMacContext = mac;
 auth.cbMacContext = sizeof(mac);

 uint64_t remaining = size;
 do {
  DWORD wanted = static_cast<DWORD>(remaining > sizeof(encrypted) ? sizeof(encrypted) : remaining);
  DWORD count = 0;
  if (wanted > 0 && (!ReadFile(input, encrypted, wanted, &count, nullptr) || count != wanted)) {
   cerr << "Could not read the encrypted data\n";
   return false;
  }
  remaining -= wanted;
  auth.dwFlags |= BCRYPT_AUTH_MODE_CHAIN_CALLS_FLAG;
  if (remaining == 0) auth.dwFlags &= ~BCRYPT_AUTH_MODE_CHAIN_CALLS_FLAG;
  ULONG produced = 0;
  NTSTATUS status = BCryptDecrypt(key, wanted == 0 ? nullptr : encrypted, wanted,
   &auth, iv, sizeof(iv), wanted == 0 ? nullptr : data, wanted, &produced, 0);
  if (status < 0 || produced != wanted) {
   SecureZeroMemory(data, sizeof(data));
   cerr << "Decryption failed: wrong key or changed encrypted file\n";
   return false;
  }
  DWORD stored = 0;
  bool written = true;
  if (produced > 0) written = WriteFile(output, data, produced, &stored, nullptr) != 0 && stored == produced;
  SecureZeroMemory(data, sizeof(data));
  if (!written) {
   cerr << "Could not write the decrypted data\n";
   return false;
  }
  auth.pbAuthData = nullptr;
  auth.cbAuthData = 0;
 } while (remaining > 0);
 return true;
}

int main(int argc, char* argv[]) {
 if (argc != 4) {
  cerr << "Usage: decrypt_file <encrypted input> <output> <key file>\n";
  return 1;
 }
 HANDLE input = CreateFileA(argv[1], GENERIC_READ, FILE_SHARE_READ, nullptr,
  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
 if (input == INVALID_HANDLE_VALUE) {
  cerr << "Could not open the encrypted file\n";
  return 1;
 }

 LARGE_INTEGER size{};
 unsigned char header[32]{}, tag[16]{};
 DWORD count = 0;
 bool valid = GetFileSizeEx(input, &size) != 0 && size.QuadPart >= 48 && size.QuadPart <= 1073741824ll;
 if (valid) valid = ReadFile(input, header, sizeof(header), &count, nullptr) != 0 && count == sizeof(header);
 const char magic[8] = {'S', 'P', 'L', '1', 'G', 'C', 'M', '1'};
 for (int i = 0; i < 8; i++) {
  if (header[i] != static_cast<unsigned char>(magic[i])) valid = false;
 }
 for (int i = 28; i < 32; i++) {
  if (header[i] != 0) valid = false;
 }
 uint64_t originalSize = 0;
 for (int i = 8; i < 16; i++) originalSize = (originalSize << 8) | header[i];
 if (!valid || originalSize != static_cast<uint64_t>(size.QuadPart - 48)) {
  CloseHandle(input);
  cerr << "Invalid encrypted file header or size\n";
  return 1;
 }
 LARGE_INTEGER position{};
 position.QuadPart = size.QuadPart - 16;
 valid = SetFilePointerEx(input, position, nullptr, FILE_BEGIN) != 0;
 if (valid) valid = ReadFile(input, tag, sizeof(tag), &count, nullptr) != 0 && count == sizeof(tag);
 position.QuadPart = 32;
 if (!valid || !SetFilePointerEx(input, position, nullptr, FILE_BEGIN)) {
  CloseHandle(input);
  cerr << "Could not read the authentication tag\n";
  return 1;
 }
 if (GetFileAttributesA(argv[2]) != INVALID_FILE_ATTRIBUTES) {
  CloseHandle(input);
  cerr << "The output path already exists\n";
  return 1;
 }

 BCRYPT_ALG_HANDLE algorithm = nullptr;
 BCRYPT_KEY_HANDLE key = nullptr;
 if (!openKey(argv[3], algorithm, key)) {
  CloseHandle(input);
  return 1;
 }
 string partial = string(argv[2]) + ".part";
 HANDLE output = CreateFileA(partial.c_str(), GENERIC_WRITE, 0, nullptr,
  CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY, nullptr);
 if (output == INVALID_HANDLE_VALUE) {
  BCryptDestroyKey(key);
  BCryptCloseAlgorithmProvider(algorithm, 0);
  CloseHandle(input);
  cerr << "Could not create a new partial output\n";
  return 1;
 }

 bool success = decryptData(input, output, key, header, tag, originalSize);
 bool flushed = true;
 if (success) flushed = FlushFileBuffers(output) != 0;
 bool closed = CloseHandle(output) != 0;
 CloseHandle(input);
 BCryptDestroyKey(key);
 BCryptCloseAlgorithmProvider(algorithm, 0);
 success = success && flushed && closed;
 if (success) success = MoveFileA(partial.c_str(), argv[2]) != 0;
 if (!success) {
  DeleteFileA(partial.c_str());
  cerr << "Could not save the decrypted file\n";
  return 1;
 }
 cout << "Decrypted: " << originalSize << " bytes. Authentication passed.\n";
 return 0;
}
