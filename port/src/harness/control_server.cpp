#include "harness/control_server.h"

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
namespace
{
  using NativeSocket = SOCKET;
  using SocketLength = int;
  void closeNative(NativeSocket socket) { closesocket(socket); }
} // namespace
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
namespace
{
  using NativeSocket = int;
  using SocketLength = socklen_t;
  constexpr NativeSocket INVALID_SOCKET = -1;
  void closeNative(NativeSocket socket) { close(socket); }
} // namespace
#endif

namespace orphen::harness
{
  namespace
  {
    // A reply is for reading, not for archiving a trace: past this the text is
    // cut and the reply says so. The terminal still gets all of it.
    constexpr std::size_t kMaxReplyBytes = 256 * 1024;

    bool readable(NativeSocket socket, int waitMilliseconds)
    {
      fd_set set;
      FD_ZERO(&set);
      FD_SET(socket, &set);
      timeval wait;
      wait.tv_sec = waitMilliseconds / 1000;
      wait.tv_usec = (waitMilliseconds % 1000) * 1000;
      return select(static_cast<int>(socket) + 1, &set, nullptr, nullptr, &wait) > 0;
    }

    void sendAll(NativeSocket socket, const std::string &bytes)
    {
      std::size_t sent = 0;
      while (sent < bytes.size())
      {
        const auto wrote = send(socket, bytes.data() + sent, static_cast<int>(bytes.size() - sent), 0);
        if (wrote <= 0)
        {
          return; // the client is gone; poll() will notice
        }
        sent += static_cast<std::size_t>(wrote);
      }
    }
  } // namespace

  // std::cout's buffer while a server is up: passes everything through to the
  // real one, and keeps a copy while a command is running.
  class ControlServer::TeeBuffer : public std::streambuf
  {
  public:
    explicit TeeBuffer(std::streambuf *target) : target_(target) {}

    void begin()
    {
      captured_.clear();
      dropped_ = 0;
      capturing_ = true;
    }
    std::string end()
    {
      capturing_ = false;
      if (dropped_ != 0)
      {
        captured_ += "\n[control] reply cut: " + std::to_string(dropped_) +
                     " more bytes went to the terminal only\n";
      }
      return std::move(captured_);
    }

  protected:
    int_type overflow(int_type character) override
    {
      if (character == traits_type::eof())
      {
        return traits_type::not_eof(character);
      }
      const char one = traits_type::to_char_type(character);
      keep(&one, 1);
      return target_->sputc(one);
    }
    std::streamsize xsputn(const char *text, std::streamsize count) override
    {
      keep(text, static_cast<std::size_t>(count));
      return target_->sputn(text, count);
    }
    int sync() override { return target_->pubsync(); }

  private:
    void keep(const char *text, std::size_t count)
    {
      if (!capturing_)
      {
        return;
      }
      const std::size_t room = kMaxReplyBytes - std::min(kMaxReplyBytes, captured_.size());
      const std::size_t take = std::min(room, count);
      captured_.append(text, take);
      dropped_ += count - take;
    }

    std::streambuf *target_;
    bool capturing_ = false;
    std::string captured_;
    std::size_t dropped_ = 0;
  };

  ControlServer::ControlServer(int port)
  {
#ifdef _WIN32
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0)
    {
      throw std::runtime_error("--control-port: WSAStartup failed");
    }
#endif
    const NativeSocket listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET)
    {
      throw std::runtime_error("--control-port: cannot create a socket");
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<unsigned short>(port));
    // Loopback only: this channel can poke the simulation and write files.
    inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
    if (bind(listener, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) != 0 ||
        listen(listener, 1) != 0)
    {
      closeNative(listener);
      throw std::runtime_error("--control-port: cannot listen on 127.0.0.1:" + std::to_string(port) +
                               " (already in use?)");
    }
    SocketLength length = sizeof(address);
    getsockname(listener, reinterpret_cast<sockaddr *>(&address), &length);
    port_ = ntohs(address.sin_port);
    listenSocket_ = static_cast<std::uintptr_t>(listener);

    originalCout_ = std::cout.rdbuf();
    tee_ = std::make_unique<TeeBuffer>(originalCout_);
    std::cout.rdbuf(tee_.get());
  }

  ControlServer::~ControlServer()
  {
    std::cout.rdbuf(originalCout_);
    if (hasClient_)
    {
      closeNative(static_cast<NativeSocket>(clientSocket_));
    }
    closeNative(static_cast<NativeSocket>(listenSocket_));
#ifdef _WIN32
    WSACleanup();
#endif
  }

  bool ControlServer::clientConnected() const { return hasClient_; }

  ControlServer::Poll ControlServer::poll(std::string &line, int waitMilliseconds)
  {
    const auto takeLine = [&]() {
      const std::size_t newline = inbox_.find('\n');
      if (newline == std::string::npos)
      {
        return false;
      }
      line = inbox_.substr(0, newline);
      inbox_.erase(0, newline + 1);
      if (!line.empty() && line.back() == '\r')
      {
        line.pop_back();
      }
      return true;
    };
    if (takeLine())
    {
      return Poll::Line;
    }

    if (!hasClient_)
    {
      const NativeSocket listener = static_cast<NativeSocket>(listenSocket_);
      if (!readable(listener, waitMilliseconds))
      {
        return Poll::NoData;
      }
      const NativeSocket client = accept(listener, nullptr, nullptr);
      if (client == INVALID_SOCKET)
      {
        return Poll::NoData;
      }
      // Replies are small and the client waits on each one.
      const int noDelay = 1;
      setsockopt(client, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char *>(&noDelay),
                 sizeof(noDelay));
      clientSocket_ = static_cast<std::uintptr_t>(client);
      hasClient_ = true;
      everConnected_ = true;
      inbox_.clear();
      std::cout << "[control] client connected" << std::endl;
      // The wait was spent on the accept; the caller will be back.
      waitMilliseconds = 0;
    }

    const NativeSocket client = static_cast<NativeSocket>(clientSocket_);
    if (!readable(client, waitMilliseconds))
    {
      return Poll::NoData;
    }
    char buffer[4096];
    const auto received = recv(client, buffer, sizeof(buffer), 0);
    if (received <= 0)
    {
      closeNative(client);
      hasClient_ = false;
      inbox_.clear();
      std::cout << "[control] client disconnected" << std::endl;
      return Poll::Closed;
    }
    inbox_.append(buffer, static_cast<std::size_t>(received));
    return takeLine() ? Poll::Line : Poll::NoData;
  }

  void ControlServer::beginCapture() { tee_->begin(); }

  void ControlServer::reply(bool ok)
  {
    std::cout.flush();
    const std::string text = tee_->end();
    if (!hasClient_)
    {
      return;
    }
    sendAll(static_cast<NativeSocket>(clientSocket_),
            std::string(ok ? "OK " : "ERR ") + std::to_string(text.size()) + "\n" + text);
  }

} // namespace orphen::harness
