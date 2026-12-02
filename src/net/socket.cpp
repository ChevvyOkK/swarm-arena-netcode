#include "socket.hpp"

#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace sa {

std::string Endpoint::str() const {
  return std::to_string((ip >> 24) & 0xff) + "." + std::to_string((ip >> 16) & 0xff) + "." +
         std::to_string((ip >> 8) & 0xff) + "." + std::to_string(ip & 0xff) + ":" +
         std::to_string(port);
}

#ifdef _WIN32
namespace {
struct WsaInit {
  WsaInit() {
    WSADATA d;
    WSAStartup(MAKEWORD(2, 2), &d);
  }
};
void ensure_wsa() { static WsaInit init; }
}  // namespace
#endif

UdpSocket::UdpSocket() {
#ifdef _WIN32
  ensure_wsa();
#endif
}

UdpSocket::~UdpSocket() { close(); }

void UdpSocket::close() {
  if (fd_ == kInvalid) return;
#ifdef _WIN32
  closesocket(static_cast<SOCKET>(fd_));
#else
  ::close(fd_);
#endif
  fd_ = kInvalid;
}

bool UdpSocket::bind(uint16_t port) {
  close();
#ifdef _WIN32
  SOCKET s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s == INVALID_SOCKET) return false;
  u_long nb = 1;
  ioctlsocket(s, FIONBIO, &nb);
  // Windows reports ICMP "port unreachable" as a recv error; turn that off.
  DWORD bytes = 0;
  BOOL no = FALSE;
  WSAIoctl(s, _WSAIOW(IOC_VENDOR, 12), &no, sizeof(no), nullptr, 0, &bytes, nullptr, nullptr);
  fd_ = static_cast<Handle>(s);
#else
  int s = ::socket(AF_INET, SOCK_DGRAM, 0);
  if (s < 0) return false;
  int flags = fcntl(s, F_GETFL, 0);
  fcntl(s, F_SETFL, flags | O_NONBLOCK);
  fd_ = s;
#endif
  int buf = 4 * 1024 * 1024;
  setsockopt(
#ifdef _WIN32
      static_cast<SOCKET>(fd_),
#else
      fd_,
#endif
      SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&buf), sizeof(buf));

  sockaddr_in addr;
  std::memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  addr.sin_port = htons(port);
  if (::bind(
#ifdef _WIN32
          static_cast<SOCKET>(fd_),
#else
          fd_,
#endif
          reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
    close();
    return false;
  }
  sockaddr_in bound;
  std::memset(&bound, 0, sizeof(bound));
#ifdef _WIN32
  int len = sizeof(bound);
  getsockname(static_cast<SOCKET>(fd_), reinterpret_cast<sockaddr*>(&bound), &len);
#else
  socklen_t len = sizeof(bound);
  getsockname(fd_, reinterpret_cast<sockaddr*>(&bound), &len);
#endif
  local_port_ = ntohs(bound.sin_port);
  return true;
}

int UdpSocket::recv_from(uint8_t* buf, size_t cap, Endpoint& from) {
  if (fd_ == kInvalid) return -1;
  sockaddr_in src;
  std::memset(&src, 0, sizeof(src));
#ifdef _WIN32
  int slen = sizeof(src);
  int n = ::recvfrom(static_cast<SOCKET>(fd_), reinterpret_cast<char*>(buf), static_cast<int>(cap),
                     0, reinterpret_cast<sockaddr*>(&src), &slen);
#else
  socklen_t slen = sizeof(src);
  int n = static_cast<int>(
      ::recvfrom(fd_, buf, cap, 0, reinterpret_cast<sockaddr*>(&src), &slen));
#endif
  if (n < 0) return -1;
  from.ip = ntohl(src.sin_addr.s_addr);
  from.port = ntohs(src.sin_port);
  return n;
}

bool UdpSocket::send_to(const Endpoint& to, const uint8_t* data, size_t len) {
  if (fd_ == kInvalid) return false;
  sockaddr_in dst;
  std::memset(&dst, 0, sizeof(dst));
  dst.sin_family = AF_INET;
  dst.sin_addr.s_addr = htonl(to.ip);
  dst.sin_port = htons(to.port);
#ifdef _WIN32
  int n = ::sendto(static_cast<SOCKET>(fd_), reinterpret_cast<const char*>(data),
                   static_cast<int>(len), 0, reinterpret_cast<sockaddr*>(&dst), sizeof(dst));
#else
  int n = static_cast<int>(
      ::sendto(fd_, data, len, 0, reinterpret_cast<sockaddr*>(&dst), sizeof(dst)));
#endif
  return n == static_cast<int>(len);
}

bool UdpSocket::wait_readable(int timeout_ms) {
  if (fd_ == kInvalid) return false;
#ifdef _WIN32
  WSAPOLLFD p;
  p.fd = static_cast<SOCKET>(fd_);
  p.events = POLLRDNORM;
  p.revents = 0;
  int r = WSAPoll(&p, 1, timeout_ms);
#else
  pollfd p;
  p.fd = fd_;
  p.events = POLLIN;
  p.revents = 0;
  int r = ::poll(&p, 1, timeout_ms);
#endif
  return r > 0;
}

}  // namespace sa
