#pragma once

// --control-port <port>: the control script's commands, one at a time, over a
// loopback TCP socket. See harness/control_script.h for the commands.
//
// Wire format, deliberately small enough to drive from `python -c`:
//
//   client -> server   one command per line, LF or CRLF
//   server -> client   `OK <bytes>\n` or `ERR <bytes>\n`, then exactly that
//                      many bytes of text
//
// The text is everything the process wrote to std::cout while the command ran
// -- the script's own `[script]` lines and whatever the simulation printed
// during a `step` -- so a client reads the same thing a terminal would show.
// (A few ported files print through printf; those lines reach the terminal and
// not the reply.)
//
// One client at a time, bound to 127.0.0.1 only. Harness code: nothing in the
// simulation knows this exists.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <streambuf>
#include <string>

namespace orphen::harness
{

  class ControlServer
  {
  public:
    // Port 0 asks the OS for a free one; port() says which. Throws
    // std::runtime_error when the socket cannot be opened.
    explicit ControlServer(int port);
    ~ControlServer();
    ControlServer(const ControlServer &) = delete;
    ControlServer &operator=(const ControlServer &) = delete;

    int port() const { return port_; }
    bool clientConnected() const;
    bool everConnected() const { return everConnected_; }

    enum class Poll
    {
      Line,   // `line` holds one command
      NoData, // nothing within the wait
      Closed, // the client went away (reported once)
    };
    // Waits up to waitMilliseconds for a client or a line; 0 returns at once.
    Poll poll(std::string &line, int waitMilliseconds);

    // Start collecting std::cout for the next reply.
    void beginCapture();
    // Send everything collected since beginCapture, and stop collecting.
    void reply(bool ok);

  private:
    class TeeBuffer;

    std::uintptr_t listenSocket_ = 0;
    std::uintptr_t clientSocket_ = 0;
    bool hasClient_ = false;
    bool everConnected_ = false;
    int port_ = 0;
    std::string inbox_;
    std::unique_ptr<TeeBuffer> tee_;
    std::streambuf *originalCout_ = nullptr;
  };

} // namespace orphen::harness
