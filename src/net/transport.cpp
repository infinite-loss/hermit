#include "net/transport.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#include <algorithm>
#include <cerrno>
#include <cstring>

namespace hermit {

namespace {

class Socket {
 public:
  explicit Socket(int fd = -1) : fd_(fd) {}
  ~Socket() {
    if (fd_ >= 0) ::close(fd_);
  }
  Socket(Socket&& other) noexcept : fd_(other.fd_) { other.fd_ = -1; }
  Socket& operator=(Socket&& other) noexcept {
    if (this != &other) {
      if (fd_ >= 0) ::close(fd_);
      fd_ = other.fd_;
      other.fd_ = -1;
    }
    return *this;
  }
  Socket(const Socket&) = delete;
  Socket& operator=(const Socket&) = delete;
  int fd() const { return fd_; }
  bool valid() const { return fd_ >= 0; }

 private:
  int fd_;
};

// Waits for readiness in short slices so cancellation stays responsive.
void waitFd(int fd, short events, int timeoutMs, const CancelToken& cancel, const char* what) {
  int waited = 0;
  for (;;) {
    cancel.throwIfCancelled();
    int slice = 100;
    if (timeoutMs >= 0) slice = std::max(0, std::min(slice, timeoutMs - waited));
    struct pollfd pfd {fd, events, 0};
    int r = ::poll(&pfd, 1, slice);
    if (r < 0) {
      if (errno == EINTR) continue;
      throw NetError(std::string(what) + " failed: " + std::strerror(errno));
    }
    if (r > 0) return;
    waited += slice;
    if (timeoutMs >= 0 && waited >= timeoutMs) throw NetError(std::string(what) + " timed out");
  }
}

Socket connectTcp(const Url& url, const ConnectOptions& options) {
  struct addrinfo hints {};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  struct addrinfo* list = nullptr;
  const std::string port = std::to_string(url.port);
  int rc = ::getaddrinfo(url.host.c_str(), port.c_str(), &hints, &list);
  if (rc != 0) throw NetError("cannot resolve " + url.host + ": " + ::gai_strerror(rc));
  std::unique_ptr<struct addrinfo, void (*)(struct addrinfo*)> guard(list, ::freeaddrinfo);

  std::string lastError = "no addresses";
  for (auto* ai = list; ai; ai = ai->ai_next) {
    Socket sock(::socket(ai->ai_family, ai->ai_socktype | SOCK_CLOEXEC | SOCK_NONBLOCK, ai->ai_protocol));
    if (!sock.valid()) {
      lastError = std::strerror(errno);
      continue;
    }
    if (::connect(sock.fd(), ai->ai_addr, ai->ai_addrlen) != 0) {
      if (errno != EINPROGRESS) {
        lastError = std::strerror(errno);
        continue;
      }
      try {
        waitFd(sock.fd(), POLLOUT, options.connectTimeoutMs, options.cancel, "connect");
      } catch (const NetError& e) {
        lastError = e.what();
        continue;
      }
      int err = 0;
      socklen_t len = sizeof err;
      if (::getsockopt(sock.fd(), SOL_SOCKET, SO_ERROR, &err, &len) != 0 || err != 0) {
        lastError = std::strerror(err ? err : errno);
        continue;
      }
    }
    int one = 1;
    ::setsockopt(sock.fd(), IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    return sock;
  }
  throw NetError("cannot connect to " + url.hostHeader() + ": " + lastError);
}

class TcpTransport : public Transport {
 public:
  TcpTransport(Socket sock, ConnectOptions options) : sock_(std::move(sock)), options_(std::move(options)) {}

  std::size_t read(char* buffer, std::size_t capacity) override {
    for (;;) {
      ssize_t n = ::recv(sock_.fd(), buffer, capacity, 0);
      if (n >= 0) return static_cast<std::size_t>(n);
      if (errno == EINTR) continue;
      if (errno == EAGAIN || errno == EWOULDBLOCK) {
        waitFd(sock_.fd(), POLLIN, options_.ioTimeoutMs, options_.cancel, "read");
        continue;
      }
      throw NetError(std::string("read failed: ") + std::strerror(errno));
    }
  }

  void writeAll(std::string_view data) override {
    std::size_t off = 0;
    while (off < data.size()) {
      ssize_t n = ::send(sock_.fd(), data.data() + off, data.size() - off, MSG_NOSIGNAL);
      if (n > 0) {
        off += static_cast<std::size_t>(n);
        continue;
      }
      if (errno == EINTR) continue;
      if (errno == EAGAIN || errno == EWOULDBLOCK) {
        waitFd(sock_.fd(), POLLOUT, options_.ioTimeoutMs, options_.cancel, "write");
        continue;
      }
      throw NetError(std::string("write failed: ") + std::strerror(errno));
    }
  }

 private:
  Socket sock_;
  ConnectOptions options_;
};

std::string sslErrors(const char* what) {
  std::string out = what;
  unsigned long code = 0;
  while ((code = ::ERR_get_error()) != 0) {
    char buf[256];
    ::ERR_error_string_n(code, buf, sizeof buf);
    out += ": ";
    out += buf;
  }
  return out;
}

class TlsTransport : public Transport {
 public:
  TlsTransport(Socket sock, const Url& url, ConnectOptions options) : sock_(std::move(sock)), options_(std::move(options)) {
    static const int ignoreSigpipe = (::signal(SIGPIPE, SIG_IGN), 0);
    (void)ignoreSigpipe;
    ctx_.reset(::SSL_CTX_new(::TLS_client_method()));
    if (!ctx_) throw NetError(sslErrors("cannot create TLS context"));
    ::SSL_CTX_set_min_proto_version(ctx_.get(), TLS1_2_VERSION);
#ifdef SSL_OP_IGNORE_UNEXPECTED_EOF
    ::SSL_CTX_set_options(ctx_.get(), SSL_OP_IGNORE_UNEXPECTED_EOF);
#endif
    if (options_.tlsVerify) {
      ::SSL_CTX_set_verify(ctx_.get(), SSL_VERIFY_PEER, nullptr);
      ::SSL_CTX_set_default_verify_paths(ctx_.get());
      if (!options_.caFile.empty() &&
          ::SSL_CTX_load_verify_locations(ctx_.get(), options_.caFile.c_str(), nullptr) != 1)
        throw NetError(sslErrors(("cannot load CA file " + options_.caFile).c_str()));
    } else {
      ::SSL_CTX_set_verify(ctx_.get(), SSL_VERIFY_NONE, nullptr);
    }
    ssl_.reset(::SSL_new(ctx_.get()));
    if (!ssl_) throw NetError(sslErrors("cannot create TLS session"));
    ::SSL_set_fd(ssl_.get(), sock_.fd());

    unsigned char addrBuf[sizeof(struct in6_addr)];
    const bool isIp = ::inet_pton(AF_INET, url.host.c_str(), addrBuf) == 1 || ::inet_pton(AF_INET6, url.host.c_str(), addrBuf) == 1;
    if (!isIp) ::SSL_set_tlsext_host_name(ssl_.get(), url.host.c_str());
    if (options_.tlsVerify) {
      X509_VERIFY_PARAM* param = ::SSL_get0_param(ssl_.get());
      int ok = isIp ? ::X509_VERIFY_PARAM_set1_ip_asc(param, url.host.c_str())
                    : ::X509_VERIFY_PARAM_set1_host(param, url.host.c_str(), 0);
      if (ok != 1) throw NetError("cannot configure TLS host verification");
    }

    for (;;) {
      ::ERR_clear_error();
      int r = ::SSL_connect(ssl_.get());
      if (r == 1) break;
      int err = ::SSL_get_error(ssl_.get(), r);
      if (err == SSL_ERROR_WANT_READ) {
        waitFd(sock_.fd(), POLLIN, options_.connectTimeoutMs, options_.cancel, "TLS handshake");
      } else if (err == SSL_ERROR_WANT_WRITE) {
        waitFd(sock_.fd(), POLLOUT, options_.connectTimeoutMs, options_.cancel, "TLS handshake");
      } else {
        long verify = ::SSL_get_verify_result(ssl_.get());
        if (options_.tlsVerify && verify != X509_V_OK)
          throw NetError("TLS certificate verification failed for " + url.host + ": " +
                         ::X509_verify_cert_error_string(verify));
        throw NetError(sslErrors(("TLS handshake with " + url.host + " failed").c_str()));
      }
    }
  }

  ~TlsTransport() override {
    if (ssl_) {
      ::ERR_clear_error();
      ::SSL_shutdown(ssl_.get());  // best effort, non-blocking
    }
  }

  std::size_t read(char* buffer, std::size_t capacity) override {
    for (;;) {
      ::ERR_clear_error();
      int n = ::SSL_read(ssl_.get(), buffer, static_cast<int>(std::min<std::size_t>(capacity, 1 << 30)));
      if (n > 0) return static_cast<std::size_t>(n);
      int err = ::SSL_get_error(ssl_.get(), n);
      if (err == SSL_ERROR_ZERO_RETURN) return 0;
      if (err == SSL_ERROR_WANT_READ) {
        waitFd(sock_.fd(), POLLIN, options_.ioTimeoutMs, options_.cancel, "read");
      } else if (err == SSL_ERROR_WANT_WRITE) {
        waitFd(sock_.fd(), POLLOUT, options_.ioTimeoutMs, options_.cancel, "read");
      } else if (err == SSL_ERROR_SYSCALL && (errno == 0 || errno == ECONNRESET) && ::ERR_peek_error() == 0) {
        return 0;  // peer closed without close_notify
      } else {
        throw NetError(sslErrors("TLS read failed"));
      }
    }
  }

  void writeAll(std::string_view data) override {
    std::size_t off = 0;
    while (off < data.size()) {
      ::ERR_clear_error();
      int n = ::SSL_write(ssl_.get(), data.data() + off, static_cast<int>(std::min<std::size_t>(data.size() - off, 1 << 30)));
      if (n > 0) {
        off += static_cast<std::size_t>(n);
        continue;
      }
      int err = ::SSL_get_error(ssl_.get(), n);
      if (err == SSL_ERROR_WANT_READ) waitFd(sock_.fd(), POLLIN, options_.ioTimeoutMs, options_.cancel, "write");
      else if (err == SSL_ERROR_WANT_WRITE) waitFd(sock_.fd(), POLLOUT, options_.ioTimeoutMs, options_.cancel, "write");
      else throw NetError(sslErrors("TLS write failed"));
    }
  }

 private:
  struct CtxDeleter {
    void operator()(SSL_CTX* p) const { ::SSL_CTX_free(p); }
  };
  struct SslDeleter {
    void operator()(SSL* p) const { ::SSL_free(p); }
  };
  Socket sock_;
  ConnectOptions options_;
  std::unique_ptr<SSL_CTX, CtxDeleter> ctx_;
  std::unique_ptr<SSL, SslDeleter> ssl_;
};

}  // namespace

std::unique_ptr<Transport> SocketTransportFactory::connect(const Url& url, const ConnectOptions& options) {
  Socket sock = connectTcp(url, options);
  if (url.tls()) return std::make_unique<TlsTransport>(std::move(sock), url, options);
  return std::make_unique<TcpTransport>(std::move(sock), options);
}

}  // namespace hermit
