// Create with private access from the first system call. Tighten existing
// objects without changing the user's data root or exported files.
#pragma once
#include <filesystem>
#include <stdexcept>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <aclapi.h>
#ifdef _MSC_VER
#pragma comment(lib, "advapi32.lib")
#endif
#include <sddl.h>
#include <vector>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace frame_log {
#ifdef _WIN32
class PrivateSecurity {
 public:
  PrivateSecurity() {
    HANDLE token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) throw std::runtime_error("token");
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<unsigned char> buffer(size);
    bool ok = GetTokenInformation(token, TokenUser, buffer.data(), size, &size);
    CloseHandle(token);
    LPWSTR sid = nullptr;
    if (!ok || !ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid, &sid))
      throw std::runtime_error("sid");
    std::wstring sddl = L"D:P(A;OICI;FA;;;" + std::wstring(sid) + L")";
    LocalFree(sid);
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
                                                             &descriptor_, nullptr))
      throw std::runtime_error("descriptor");
    attributes_ = {sizeof(SECURITY_ATTRIBUTES), descriptor_, FALSE};
  }
  ~PrivateSecurity() { LocalFree(descriptor_); }
  void ensure(const std::filesystem::path& path, bool directory, bool exists) {
    if (!exists) {
      if (directory) {
        if (CreateDirectoryW(path.c_str(), &attributes_)) return;
        if (GetLastError() != ERROR_ALREADY_EXISTS) throw std::runtime_error("mkdir");
      } else {
        HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &attributes_,
                               CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) { CloseHandle(h); return; }
        if (GetLastError() != ERROR_FILE_EXISTS) throw std::runtime_error("create");
      }
    }
    const auto attr = GetFileAttributesW(path.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_REPARSE_POINT) ||
        bool(attr & FILE_ATTRIBUTE_DIRECTORY) != directory) throw std::runtime_error("type");
    PACL acl;
    BOOL present, defaulted;
    if (!GetSecurityDescriptorDacl(descriptor_, &present, &acl, &defaulted) ||
        SetNamedSecurityInfoW(const_cast<wchar_t*>(path.c_str()), SE_FILE_OBJECT,
          DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr, nullptr,
          acl, nullptr) != ERROR_SUCCESS) throw std::runtime_error("acl");
  }
 private:
  PSECURITY_DESCRIPTOR descriptor_ = nullptr;
  SECURITY_ATTRIBUTES attributes_{};
};
#endif
inline void private_path(const std::filesystem::path& p, bool directory, bool exists) {
#ifdef _WIN32
  static PrivateSecurity security;
  security.ensure(p, directory, exists);
#else
  const mode_t mode = directory ? 0700 : 0600;
  if (!exists) {
    if (directory) {
      if (::mkdir(p.c_str(), mode) == 0) return;
    } else {
      const int fd = ::open(p.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, mode);
      if (fd >= 0) { ::close(fd); return; }
    }
    if (errno != EEXIST) throw std::runtime_error("create");
  }
  struct stat st{};
  if (::lstat(p.c_str(), &st) || (directory ? !S_ISDIR(st.st_mode) : !S_ISREG(st.st_mode)) ||
      st.st_uid != ::geteuid()) throw std::runtime_error("type");
  // Keep any restrictions already imposed by the owner, including mode 000.
  if ((st.st_mode & 07777 & ~mode) && ::chmod(p.c_str(), st.st_mode & mode))
    throw std::runtime_error("chmod");
#endif
}
}  // namespace frame_log
