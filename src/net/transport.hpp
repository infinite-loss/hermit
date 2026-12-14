// Byte-stream transports (Strategy) and the factory that creates them
// (Abstract Factory). The HTTP client only depends on these interfaces, which
// lets tests substitute scripted in-memory transports.
#pragma once

#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

#include "core/util.hpp"
#include "net/url.hpp"

namespace hermit {

class NetError : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

struct ConnectOptions {
  int connectTimeoutMs = 15000;
  int ioTimeoutMs = 600000;  // max silence between bytes
  bool tlsVerify = true;
  std::string caFile;  // extra CA bundle / self-signed certificate (PEM)
  CancelToken cancel;
};

class Transport {
 public:
  virtual ~Transport() = default;
  // Returns 0 at end of stream.
  virtual std::size_t read(char* buffer, std::size_t capacity) = 0;
  virtual void writeAll(std::string_view data) = 0;
};

class TransportFactory {
 public:
  virtual ~TransportFactory() = default;
  virtual std::unique_ptr<Transport> connect(const Url& url, const ConnectOptions& options) = 0;
};

// Real sockets: plain TCP for http://, OpenSSL for https://.
class SocketTransportFactory : public TransportFactory {
 public:
  std::unique_ptr<Transport> connect(const Url& url, const ConnectOptions& options) override;
};

}  // namespace hermit
