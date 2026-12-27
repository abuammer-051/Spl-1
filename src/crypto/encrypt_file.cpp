#include <windows.h>
#include <bcrypt.h>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <string>

using namespace std;

static bool createKeyFile(const char* path) {
 unsigned char bytes[32];
 if (BCryptGenRandom(nullptr, bytes, sizeof(bytes), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
  cerr << "Could not generate the key\n";
  return false;
 }
 HANDLE file = CreateFileA(path, GENERIC_WRITE, 0, nullptr,
  CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
 if (file == INVALID_HANDLE_VALUE) {
  SecureZeroMemory(bytes, sizeof(bytes));
  cerr << "Could not create a new key file\n";
  return false;
 }
 DWORD stored = 0;
 bool written = WriteFile(file, bytes, sizeof(bytes), &stored, nullptr) != 0;
 SecureZeroMemory(bytes, sizeof(bytes));
 bool flushed = FlushFileBuffers(file) != 0;
 bool closed = CloseHandle(file) != 0;
 if (!written || stored != 32 || !flushed || !closed) {
  DeleteFileA(path);
  cerr << "Could not save the key\n";
  return false;
 }
 cout << "Key file created. Use the same key file for decryption.\n";
 return true;
}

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

static bool encryptData(HANDLE input, HANDLE output, BCRYPT_KEY_HANDLE key, uint64_t size) {
 unsigned char header[32] = {'S', 'P', 'L', '1', 'G', 'C', 'M', '1'};
 for (int i = 0; i < 8; i++) header[8 + i] = static_cast<unsigned char>(size >> (56 - 8 * i));
 if (BCryptGenRandom(nullptr, header + 16, 12, BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
  cerr << "Could not generate the file nonce\n";
  return false;
 }
 DWORD stored = 0;
 if (!WriteFile(output, header, sizeof(header), &stored, nullptr) || stored != sizeof(header)) {
  cerr << "Could not write the encrypted header\n";
  return false;
 }

 unsigned char data[65536], encrypted[65536];
 unsigned char tag[16]{}, mac[16]{}, iv[16]{};
 BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO auth;
 BCRYPT_INIT_AUTH_MODE_INFO(auth);
 auth.pbNonce = header + 16;
 auth.cbNonce = 12;
 auth.pbAuthData = header;
 auth.cbAuthData = sizeof(header);
 auth.pbTag = tag;
 auth.cbTag = sizeof(tag);
 auth.pbMacContext = mac;
 auth.cbMacContext = sizeof(mac);

 uint64_t remaining = size;
 do {
  DWORD wanted = static_cast<DWORD>(remaining > sizeof(data) ? sizeof(data) : remaining);
  DWORD count = 0;
  if (wanted > 0 && (!ReadFile(input, data, wanted, &count, nullptr) || count != wanted)) {
   SecureZeroMemory(data, sizeof(data));
   cerr << "Could not read the input file\n";
   return false;
  }
  remaining -= wanted;
  auth.dwFlags |= BCRYPT_AUTH_MODE_CHAIN_CALLS_FLAG;
  if (remaining == 0) auth.dwFlags &= ~BCRYPT_AUTH_MODE_CHAIN_CALLS_FLAG;
  ULONG produced = 0;
  NTSTATUS status = BCryptEncrypt(key, wanted == 0 ? nullptr : data, wanted,
   &auth, iv, sizeof(iv), wanted == 0 ? nullptr : encrypted, wanted, &produced, 0);
  SecureZeroMemory(data, sizeof(data));
  if (status < 0 || produced != wanted) {
   cerr << "Encryption failed\n";
   return false;
  }
  if (produced > 0 && (!WriteFile(output, encrypted, produced, &stored, nullptr) || stored != produced)) {
   cerr << "Could not write the encrypted data\n";
   return false;
  }
  auth.pbAuthData = nullptr;
  auth.cbAuthData = 0;
 } while (remaining > 0);

 if (!WriteFile(output, tag, sizeof(tag), &stored, nullptr) || stored != sizeof(tag)) {
  cerr << "Could not write the authentication tag\n";
  return false;
 }
 return true;
}

int main(int argc, char* argv[]) {
 if (argc == 3 && string(argv[1]) == "--keygen") return createKeyFile(argv[2]) ? 0 : 1;
 if (argc != 4) {
  cerr << "Usage: encrypt_file <input> <encrypted output> <key file>\n";
  cerr << "Create a key: encrypt_file --keygen <key file>\n";
  return 1;
 }

 HANDLE input = CreateFileA(argv[1], GENERIC_READ, FILE_SHARE_READ, nullptr,
  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
 if (input == INVALID_HANDLE_VALUE) {
  cerr << "Could not open the input file\n";
  return 1;
 }
 LARGE_INTEGER size{};
 if (!GetFileSizeEx(input, &size) || size.QuadPart < 0 || size.QuadPart > 1073741776ll) {
  CloseHandle(input);
  cerr << "Encrypted file must fit the 1 GB transfer limit, including its 48-byte overhead\n";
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

 bool success = encryptData(input, output, key, static_cast<uint64_t>(size.QuadPart));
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
  cerr << "Could not save the encrypted file\n";
  return 1;
 }
 cout << "Encrypted: " << size.QuadPart << " bytes using AES-256-GCM\n";
 return 0;
}
